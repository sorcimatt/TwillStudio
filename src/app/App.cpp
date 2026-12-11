#include "app/App.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <set>

#include "app/ArrangementView.h"
#include "app/DemoSong.h"
#include "app/FactorySounds.h"
#include "app/InstrumentView.h"
#include "app/MixerView.h"
#include "app/Paper.h"
#include "app/PianoRollView.h"
#include "app/PresetLoader.h"
#include "app/SongNames.h"
#include "Version.h"
#include "engine/PlaitsVoice.h"
#include "model/FmBank.h"
#include "model/MidiFile.h"
#include "plaits/resources.h"  // the six-op FM engines' built-in banks, for patch names
#include "model/ProjectFile.h"

namespace twill {

namespace {
// Sizes, in layout units (x2 on the Brick Pro); see the arrangement's for the reasoning.
constexpr float kTopBarH = 32, kHintBarH = 28, kTopText = 16, kHintText = 13;
constexpr float kPanelW = 250, kPanelTitle = 18, kPanelText = 13, kPanelRowH = 24;
constexpr uint64_t kAutosaveDelayUs = 3000000;  // save 3 s after the last edit
constexpr int kStrip = 32;                      // see App::draw
}  // namespace

namespace {
#ifdef __EMSCRIPTEN__
constexpr bool kLoadInBackground = false;  // the web build has no threads
#else
constexpr bool kLoadInBackground = true;
#endif
}  // namespace

App::App(Platform& platform) : p_(platform), loader_(std::make_unique<PresetLoader>(platform, kLoadInBackground)) {}
App::~App() = default;

bool App::start() {
  platform_scale_ = scale_ = p_.ui_scale();
  load_settings();
  load_midi_map();
  // A computer's own zoom and UI size (never set on a handheld: its layout stays as it is).
  static const char* const kZoomKeys[] = {"view.arrange_wide", "view.arrange_tall", "view.roll_wide", "view.roll_tall"};
  for (int z = 0; z < int(Zoom::kCount); ++z)
    zoom_[z] = zoom_clamp(Zoom(z), std::atoi(setting(kZoomKeys[z]).c_str()));
  for (int s : kUiSizes)
    if (std::atoi(setting("ui.size").c_str()) == s) ui_size_ = s;
  scale_ = platform_scale_ * float(ui_size_) / 100;
  if (p_.computer() && !setting("ui.window").empty()) {  // the window where it was last time
    p_.restore_window(setting("ui.window"));
    platform_scale_ = p_.ui_scale();  // another screen may have another scaling
    scale_ = platform_scale_ * float(ui_size_) / 100;
  }
  if (int n = make_factory_sounds(p_)) p_.log("made %d factory sounds", n);
  p_.make_dir(kSoundFontsFolder);  // where .sf2 files go (model/Sf2.h)
  std::vector<uint8_t> bytes;
  std::string error;
  bool loaded = p_.read_file(kAutosaveName, bytes) &&
                load_project(bytes.data(), bytes.size(), project_, error) && !project_.tracks.empty();
  if (!loaded) {
    if (!error.empty()) p_.log("autosave not loaded: %s", error.c_str());
    project_ = make_demo_song();
  }
  open_.assign(project_.tracks.size(), Placement{});
  validate_open_clips();
  check_soundfonts();

  engine_ = std::make_unique<Engine>(p_.max_voices(), p_.max_synth_voices());
  if (const int helpers = p_.audio_helper_threads(); helpers > 0) {
    engine_->start_workers(helpers, p_.audio_helper_priority(), p_.audio_real_time());
    p_.log("voices render on %d threads", engine_->workers() + 1);
  }
  engine_->set_output_boost_db(float(boost_db_));
  sync_host_ = p_.make_sync_host();
  arrangement_ = std::make_unique<ArrangementView>(*this);
  roll_ = std::make_unique<PianoRollView>(*this);
  instrument_ = std::make_unique<InstrumentView>(*this);
  mixer_ = std::make_unique<MixerView>(*this);
  sync_engine();
  // The quick start page, once: on the first start with this data folder (not in tests).
  if (p_.real_time() && !quick_start_seen_) {
    quick_start_seen_ = true;
    quick_start_pending_ = true;
    save_settings();
  }

  midi_sender_ = std::make_unique<MidiSender>(*engine_, p_.midi());
  const bool ok = open_audio();
  if (p_.real_time() && p_.midi()) midi_sender_->start_thread();
  saved_revision_ = history_.revision();
  return ok;
}

bool App::open_audio() {
  // Low asks for 256 frames, which a handheld's platform raises to its 512 minimum.
  // Where the device runs at another rate (sndstation hands over the device's own), the engine's
  // 48 kHz is converted on the way out, so the music keeps its pitch. The rate is looked at each
  // block: a device can move to another (the platform pauses it for that).
  const bool ok = p_.audio_open(Engine::kSampleRate, safe_audio() ? 1024 : 256, [](void* user, float* out, int frames) {
    App* app = static_cast<App*>(user);
    const int rate = app->p_.audio_info().sample_rate;
    if (rate <= 0 || rate == Engine::kSampleRate) {
      app->engine_->render(out, frames);
      return;
    }
    if (app->out_rs_.out_rate() != rate) app->out_rs_.reset(Engine::kSampleRate, rate);
    app->out_rs_.process(out, frames, [](void* u, float* buf, int n) { static_cast<App*>(u)->engine_->render(buf, n); }, app);
  }, this);
  AudioInfo ai = p_.audio_info();
  if (p_.system_sets_audio_buffer())
    p_.log("audio %s: %d Hz, %d frames per block (the system's setting)", ok ? "open" : "FAILED", ai.sample_rate,
           ai.block_frames);
  else
    p_.log("audio %s: %d Hz, %d frames per block (%s buffer%s)", ok ? "open" : "FAILED", ai.sample_rate,
           ai.block_frames, safe_audio() ? "Safe" : "Low", audio_pref_ < 0 ? ", this system's default" : "");
  if (ok && ai.sample_rate > 0 && ai.sample_rate != Engine::kSampleRate)
    p_.log("audio: the device runs at %d Hz; the engine's %d Hz is converted to it", ai.sample_rate, Engine::kSampleRate);
  // Without an output nothing plays, and Start would seem broken: said on screen, not only in the log.
  audio_ok_ = ok;
  if (!ok) message(kNoSoundMessage, 8);
  // MIDI out leaves when the audio around it reaches the speaker: about two blocks after rendering
  // (plus the master limiter's look-ahead).
  output_latency_ = 2 * ai.block_frames + Engine::kOutputDelay;
  block_frames_ = std::max(1, ai.block_frames);
  midi_sender_->set_latency_us(int64_t(output_latency_) * 1000000 / std::max(1, ai.sample_rate));
  return ok;
}

void App::set_safe_audio(bool on) {
  if (on == safe_audio() && audio_pref_ >= 0) return;
  const bool reopen = on != safe_audio();
  audio_pref_ = on ? 1 : 0;
  save_settings();
  if (!reopen) return;
  p_.audio_close();
  open_audio();
}

std::string App::audio_buffer_text() const {
  const AudioInfo ai = p_.audio_info();
  char b[32];
  std::snprintf(b, sizeof b, "%s, %d ms", safe_audio() ? "Safe" : "Low",
                ai.sample_rate > 0 ? int(ai.block_frames * 1000.0 / ai.sample_rate + 0.5) : 0);
  return b;
}

void App::stop() {
  // A computer's window opens where it was, next time.
  if (p_.computer()) {
    const std::string where = p_.window_placement();
    if (!where.empty()) set_setting("ui.window", where);
  }
  // For anyone reporting dropouts: the log says how close the audio came to its limit.
  p_.log("audio load: highest %.0f%%, %u blocks late", engine_->load_highest() * 100, unsigned(engine_->late_blocks()));
  autosave(true);
  if (awake_) p_.keep_awake(awake_ = false);
  p_.audio_close();
  midi_sender_.reset();
}

// --- State the views share ------------------------------------------------------------------

void App::set_track(int t) {
  t = std::max(0, std::min(t, int(project_.tracks.size()) - 1));
  if (t == track_) return;
  track_ = t;
  invalidate_all();
}

void App::validate_open_clips() {
  open_.resize(project_.tracks.size());
  for (size_t t = 0; t < project_.tracks.size(); ++t) {
    const auto& arr = project_.tracks[t].arrangement;
    bool still_there = std::find(arr.begin(), arr.end(), open_[t]) != arr.end();
    if (!still_there) {
      // Keep showing the same clip if it's still placed somewhere; else the track's first.
      auto same = std::find_if(arr.begin(), arr.end(),
                               [&](const Placement& p) { return p.clip_id == open_[t].clip_id; });
      open_[t] = same != arr.end() ? *same : arr.empty() ? Placement{} : arr.front();
    }
  }
}

const Placement* App::open_placement() const {
  if (track_ >= int(open_.size()) || open_[size_t(track_)].clip_id == 0) return nullptr;
  return &open_[size_t(track_)];
}

Clip* App::open_clip() {
  const Placement* pl = open_placement();
  return pl ? project_.find_clip(pl->clip_id) : nullptr;
}

void App::open(int track, const Placement& pl) {
  if (track < 0 || track >= int(open_.size())) return;
  open_[size_t(track)] = pl;
  set_track(track);
  invalidate_all();
}

void App::toggle_recording() {
  recording_ = !recording_;
  message(recording_ ? "Recording from MIDI: play to record into the clip" : "Recording off");
  invalidate(top_bar_);
}

std::string App::build_id() { return std::string(TWILL_VERSION) + " " + TWILL_COMMIT; }

void App::open_main_menu() {
  arrangement_->open_main_menu();
  menu_panel_ = true;
}

void App::toggle_screen_menu() {
  if (inspector_open() && menu_panel_) {
    close_inspector();
    return;
  }
  // What the screen shows: the song in the arrangement (and the mixer), the open clip in the roll,
  // the track in the sound view.
  if (view_ == View::PianoRoll && open_clip()) roll_->open_clip_settings();
  else if (view_ == View::Instrument) open_track_settings(track_);
  else arrangement_->open_main_menu();
  menu_panel_ = true;
}

void App::step_view(int by) {
  const View order[] = {View::Arrangement, View::PianoRoll, View::Instrument, View::Mixer};
  const int n = 4;
  int i = 0;
  while (order[i] != view_) ++i;
  show(order[(i + by % n + n) % n]);
}

void App::show(View v) {
  if (v == view_) return;
  if (view_ == View::PianoRoll) roll_->let_go();  // a key held down with the pointer
  if (view_ == View::Instrument) instrument_->leave();  // the sample recorder closes
  view_ = v;
  close_inspector();
  invalidate_all();
}

std::shared_ptr<const SampleData> App::load_sample(const std::string& path, std::string* error) {
  auto it = samples_.find(path);
  if (it != samples_.end()) return it->second;
  auto failed = sample_errors_.find(path);
  if (failed != sample_errors_.end()) {
    if (error) *error = failed->second;
    return nullptr;
  }
  std::string err, file;
  int left = 0, right = -1;
  std::shared_ptr<const Sf2Index> index;
  if (parse_sf2_sample_ref(path, file, left, right)) index = sf2_index(file, &err);
  std::shared_ptr<const SampleData> s = err.empty() ? read_sample(p_, path, err, index.get()) : nullptr;
  if (!s) {
    sample_errors_[path] = err;
    if (error) *error = err;
    return nullptr;
  }
  samples_[path] = s;
  return s;
}

const uint8_t* App::load_fm_bank(const std::string& path, std::string* error) {
  auto it = fm_banks_.find(path);
  if (it != fm_banks_.end()) return it->second.data();
  auto failed = fm_bank_errors_.find(path);
  if (failed != fm_bank_errors_.end()) {
    if (error) *error = failed->second;
    return nullptr;
  }
  std::vector<uint8_t> bytes, bank;
  std::string err, warning;
  if (!p_.read_file(path.c_str(), bytes)) err = "Can't read " + path;
  else if (!parse_fm_bank(bytes.data(), bytes.size(), bank, err, &warning)) err += ": " + path;
  if (!err.empty()) {
    fm_bank_errors_[path] = err;
    if (error) *error = err;
    return nullptr;
  }
  if (!warning.empty()) message(warning);
  // A std::map's elements stay where they are as others are added, so the pointer holds.
  return fm_banks_.emplace(path, std::move(bank)).first->second.data();
}

size_t App::loaded_sample_bytes() const {
  size_t n = 0;
  for (const auto& s : samples_) n += s.second->bytes();
  return n;
}

const Multisample* App::load_multisample(const std::string& path, std::string* error) {
  auto it = multisamples_.find(path);
  if (it != multisamples_.end()) return it->second.get();
  auto failed = multisample_errors_.find(path);
  if (failed != multisample_errors_.end()) {
    if (error) *error = failed->second;
    return nullptr;
  }
  if (error) error->clear();
  if (!multisample_loading(path)) {
    load_queue_.push_back(path);
    pump_loads();
    // Without threads it has loaded already.
    it = multisamples_.find(path);
    if (it != multisamples_.end()) return it->second.get();
    failed = multisample_errors_.find(path);
    if (failed != multisample_errors_.end() && error) *error = failed->second;
  }
  return nullptr;
}

bool App::multisample_loading(const std::string& path) const {
  if (!loader_->idle() && loader_->path() == path) return true;
  return std::find(load_queue_.begin(), load_queue_.end(), path) != load_queue_.end();
}

bool App::loading_status(std::string& name, int& done, int& total) const {
  if (loader_->idle()) return false;
  name = preset_name(loader_->path());
  done = loader_->done();
  total = loader_->total();
  return true;
}

void App::pump_loads() {
  for (;;) {
    PresetLoader::Result r;
    if (loader_->take(r)) {
      for (auto& s : r.samples) samples_.emplace(s.first, s.second);
      for (auto& e : r.sample_errors) sample_errors_[e.first] = e.second;
      if (r.preset) {
        multisamples_[r.path] = r.preset;
        multisample_missing_[r.path] = r.missing;
        if (r.missing) p_.log("multisample %s: %d of %zu samples missing", r.path.c_str(), r.missing, r.preset->zones.size());
      } else {
        multisample_errors_[r.path] = r.error;
        p_.log("multisample %s: %s", r.path.c_str(), r.error.c_str());
      }
      ++loads_done_;
      if (notice_pick_.path == r.path) {
        const int track = notice_pick_.track;
        notice_pick_ = Pick();
        if (r.preset && track >= 0 && track < int(project_.tracks.size()) && project_.tracks[size_t(track)].sampler.preset == r.path)
          preset_notice(track, r.path, *r.preset);
      }
      if (pick_.path == r.path) {
        const int track = pick_.track;
        pick_ = Pick();
        if (r.preset && track >= 0 && track < int(project_.tracks.size())) {
          apply_pick(track, r.path, *r.preset);
        } else if (!r.preset) {
          message(r.error);
        }
      }
      invalidate_all();
    }
    if (!loader_->idle() || load_queue_.empty()) return;
    PresetLoader::Job job;
    job.path = load_queue_.front();
    load_queue_.pop_front();
    job.have = samples_;
    if (const size_t budget = p_.sample_budget()) {
      const size_t used = loaded_sample_bytes();
      job.budget = used < budget ? budget - used : 1;
    }
    loader_->start(std::move(job));
    if (!kLoadInBackground) continue;  // finished already: take it
    return;
  }
}

void App::finish_loading() {
  while (!loader_->idle() || !load_queue_.empty()) {
    loader_->wait();
    pump_loads();
  }
}

void App::pick_multisample(int track, const std::string& path) {
  retry_multisample(path);
  pick_ = Pick{track, path};
  if (const Multisample* m = load_multisample(path)) {
    pick_ = Pick();
    apply_pick(track, path, *m);
  }
}

void App::apply_pick(int track, const std::string& path, const Multisample& m) {
  Track t = project_.tracks[size_t(track)];
  t.sampler.preset = path;
  apply_preset_envelope(t, m);
  history_.change_track(track, t);
  preset_notice(track, path, m);
}

void App::preset_notice(int track, const std::string& path, const Multisample& m) {
  const Track& t = project_.tracks[size_t(track)];
  const int missing = multisample_missing(path);
  // A track playing one note at a time can't play chords on it: worth saying, though how the
  // preset will be played is the user's choice, so the voices are left alone.
  const bool one_voice = t.voices <= 1;
  if (m.unused.empty() && !missing && !one_voice) {
    message(m.name + " loaded");
    return;
  }
  // What it has that the app doesn't play, said once, when it's picked.
  std::string text;
  if (!m.unused.empty()) {
    text = "It plays, but not everything in it is played here: ";
    for (size_t i = 0; i < m.unused.size(); ++i)
      text += (i == 0 ? "" : i + 1 == m.unused.size() ? " and " : ", ") + m.unused[i];
    text += ". The track's filter, envelope and modulators can stand in for some of it.";
  }
  if (missing) {
    text += (text.empty() ? "" : " ") + std::to_string(missing) + (missing == 1 ? " zone's sample" : " zones' samples") +
            " couldn't be read, so " + (missing == 1 ? "it is" : "they are") + " silent.";
  }
  if (one_voice)
    text += std::string(text.empty() ? "" : " ") + "This track plays one note at a time (Voices: " + voices_label(t.voices) +
            "). To play chords on it, raise Voices in the sound view.";
  show_notice(m.name + " loaded", text);
}

void App::apply_preset_envelope(Track& t, const Multisample& m) {
  if (!m.has_envelope) return;
  t.tone.attack = env_value(m.envelope.attack);
  t.tone.decay = env_value(m.envelope.decay);
  t.tone.sustain = m.envelope.sustain;
  t.tone.release = env_value(m.envelope.release);
}

std::shared_ptr<const Sf2Index> App::sf2_index(const std::string& file, std::string* error) {
  auto it = sf2_indexes_.find(file);
  if (it != sf2_indexes_.end()) return it->second;
  auto failed = sf2_index_errors_.find(file);
  if (failed == sf2_index_errors_.end()) {
    auto index = std::make_shared<Sf2Index>();
    std::string err;
    if (load_sf2_index(p_, file, *index, err)) return sf2_indexes_[file] = index;
    p_.log("soundfont %s: %s", file.c_str(), err.c_str());
    failed = sf2_index_errors_.emplace(file, err).first;
  }
  if (error) *error = failed->second;
  return nullptr;
}

bool App::sf2_preset(const std::string& ref, Multisample& out, std::string& error) {
  std::string file;
  int bank = 0, program = 0;
  if (!parse_sf2_preset_ref(ref, file, bank, program)) {
    error = "Not a SoundFont preset";
    return false;
  }
  std::shared_ptr<const Sf2Index> index = sf2_index(file, &error);
  return index && sf2_preset_multisample(*index, file, bank, program, out, error);
}

std::string App::preset_name(const std::string& path) const {
  if (is_sf2_ref(path)) {
    std::string file;
    int bank = 0, program = 0;
    std::shared_ptr<const Sf2Index> index;
    if (parse_sf2_preset_ref(path, file, bank, program)) {
      auto it = sf2_indexes_.find(file);  // the name, if the file has been read; not read for it
      if (it != sf2_indexes_.end()) index = it->second;
    }
    return sf2_display_name(path, index.get());
  }
  std::string name = path.substr(path.find_last_of('/') + 1);
  return name.substr(0, name.find_last_of('.'));
}

void App::drop_unused_loads() {
  for (auto it = load_queue_.begin(); it != load_queue_.end();) {
    bool named = pick_.path == *it;
    for (const Track& t : project_.tracks) named |= t.sampler.preset == *it;
    it = named ? it + 1 : load_queue_.erase(it);
  }
}

void App::check_soundfonts() {
  std::vector<std::string> missing;
  int tracks = 0;
  for (const Track& t : project_.tracks) {
    std::string file;
    int bank = 0, program = 0;
    if (t.instrument != InstrumentType::Sampler || t.sampler.mode != SamplerMode::Multi ||
        !parse_sf2_preset_ref(t.sampler.preset, file, bank, program))
      continue;
    std::vector<uint8_t> first;
    if (p_.read_file_range(file.c_str(), 0, 1, first)) {  // there: what failed before is tried again
      sf2_index_errors_.erase(file);
      retry_multisample(t.sampler.preset);
      continue;
    }
    ++tracks;
    const std::string name = file.substr(file.find_last_of('/') + 1);
    if (std::find(missing.begin(), missing.end(), name) == missing.end()) missing.push_back(name);
  }
  if (missing.empty()) return;
  std::string names;
  for (size_t i = 0; i < missing.size(); ++i)
    names += (i == 0 ? "" : i + 1 == missing.size() ? " and " : ", ") + missing[i];
  soundfont_warning_ = ("SoundFont " + names + (missing.size() == 1 ? " isn't" : " aren't") + " in the soundfonts folder: " +
          std::to_string(tracks) + (tracks == 1 ? " track is" : " tracks are") + " silent until " +
          (missing.size() == 1 ? "it's" : "they're") + " put back");
}

void App::show_notice(std::string title, std::string text) {
  notice_title_ = std::move(title);
  notice_text_ = std::move(text);
  invalidate_all();
}

size_t App::multisample_bytes(const std::string& preset) const {
  auto m = multisamples_.find(preset);
  if (m == multisamples_.end()) return 0;
  std::set<std::string> seen;
  size_t n = 0;
  for (const Zone& z : m->second->zones) {
    if (!seen.insert(z.sample).second) continue;
    auto s = samples_.find(z.sample);
    if (s != samples_.end()) n += s->second->bytes();
  }
  return n;
}

int App::multisample_missing(const std::string& path) const {
  auto it = multisample_missing_.find(path);
  return it == multisample_missing_.end() ? 0 : it->second;
}

void App::free_unused_samples() {
  const uint64_t now = p_.micros();
  if (now - unused_checked_us_ < 500000 && unused_checked_us_ != 0) return;
  unused_checked_us_ = now;
  // In use: anything a track names (whatever its instrument, so switching back doesn't reload).
  // The newest snapshot matches the project here (sync_engine() ran earlier in the frame).
  // A multisample's samples count as named by the tracks that use its preset.
  auto used = [&](const std::string& path) {
    for (const Track& t : project_.tracks) {
      if (t.sampler.sample == path) return true;
      for (const KitSlot& k : t.sampler.kit)
        if (k.sample == path) return true;
      if (!t.sampler.preset.empty()) {
        auto m = multisamples_.find(t.sampler.preset);
        if (m != multisamples_.end())
          for (const Zone& z : m->second->zones)
            if (z.sample == path) return true;
      }
    }
    return false;
  };
  // Presets no track names are forgotten (their samples go below); using one again loads it again.
  for (auto it = multisamples_.begin(); it != multisamples_.end();) {
    bool named = false;
    for (const Track& t : project_.tracks) named |= t.sampler.preset == it->first;
    if (named || pick_.path == it->first) {
      ++it;
    } else {
      multisample_missing_.erase(it->first);
      it = multisamples_.erase(it);
    }
  }
  const uint64_t callbacks = engine_->callbacks();
  for (auto it = samples_.begin(); it != samples_.end();) {
    if (used(it->first)) {
      unused_samples_.erase(it->first);
      ++it;
      continue;
    }
    auto u = unused_samples_.find(it->first);
    if (u == unused_samples_.end()) {
      unused_samples_[it->first] = UnusedSample{snapshot_counter_, callbacks};
      ++it;
    } else if (it->second.use_count() > 1) {  // held elsewhere (a preview, the waveform)
      u->second.callbacks = callbacks;
      ++it;
    } else if (engine_->playing_revision() >= u->second.snapshot && callbacks >= u->second.callbacks + 2) {
      unused_samples_.erase(u);
      it = samples_.erase(it);
    } else {
      ++it;
    }
  }
}

void App::audition(int track, int pitch) {
  sync_engine();  // a change made just before (a new patch, say) is in the note
  if (!engine_->playing()) engine_->audition(track, uint8_t(std::max(0, std::min(127, pitch))), 0.3f);
}

void App::listen(int track) {
  if (track < 0 || track >= int(project_.tracks.size())) return;
  const Track& t = project_.tracks[size_t(track)];
  int note = 60;
  if (t.instrument == InstrumentType::Sampler) note = t.sampler.mode == SamplerMode::Kit ? kKitFirstNote : t.sampler.root;
  audition(track, note);
}

void App::open_track_settings(int track) { arrangement_->open_track_settings(track); }

void App::message(const std::string& text, int seconds) {
  message_ = text;
  message_until_us_ = p_.micros() + uint64_t(std::max(1, seconds)) * 1000000;
  invalidate(hint_bar_);
}

void App::message_undoable(const std::string& text) {
  message(text + ": " + (p_.computer() ? std::string("Ctrl+Z") : key_name("Sel+B")) + " undoes", 4);
}

namespace {
constexpr const char* kProjectsFolder = "projects";
constexpr const char* kRendersFolder = "renders";
const char kNameChars[] = " ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";

std::string file_safe(const std::string& name) {
  std::string out;
  for (char c : name) out += (std::isalnum(static_cast<unsigned char>(c)) || c == '-' || c == '_' || c == ' ') ? c : '_';
  while (!out.empty() && out.back() == ' ') out.pop_back();
  return out.empty() ? std::string("Untitled") : out;
}
}  // namespace

namespace {
// A track still has the name it was made with ("Track 5"), not one chosen for it.
bool default_track_name(const std::string& name) {
  if (name.empty()) return true;
  if (name.rfind("Track ", 0) != 0 || name.size() == 6) return false;
  for (size_t i = 6; i < name.size(); ++i)
    if (!std::isdigit(static_cast<unsigned char>(name[i]))) return false;
  return true;
}
}  // namespace

void App::open_sound_presets(int track) {
  if (track < 0 || track >= int(project_.tracks.size())) return;
  const bool kit = is_kit(project_.tracks[size_t(track)]);
  const char* folder = kit ? kKitsFolder : kSoundsFolder;
  const std::string ext = kit ? ".twillkit" : ".twillsound";
  std::vector<InspectorField> list;
  auto none = [] { return std::string(""); };
  if (kit) {
    list.push_back({"Factory kit", none, nullptr, [this, track] {
                      Track t = factory_kit_track();
                      load_sound_preset(track, t, "Factory kit");
                    }});
  }
  std::vector<Platform::DirEntry> entries;
  p_.list_dir(folder, entries);
  for (const auto& e : entries) {
    if (e.is_dir || e.name.size() <= ext.size() || e.name.compare(e.name.size() - ext.size(), ext.size(), ext) != 0) continue;
    const std::string name = e.name.substr(0, e.name.size() - ext.size());
    const std::string path = std::string(folder) + "/" + e.name;
    list.push_back({name, none, nullptr, [this, track, name, path] {
                      std::vector<uint8_t> bytes;
                      Track t;
                      std::string error;
                      if (!p_.read_file(path.c_str(), bytes) || !load_sound(bytes.data(), bytes.size(), t, error)) {
                        message(error.empty() ? "Couldn't read " + path : "Couldn't load: " + error);
                        return;
                      }
                      load_sound_preset(track, t, name);
                    }});
  }
  if (list.empty())
    list.push_back({kit ? "No saved kits yet" : "No saved sound presets yet", none, nullptr});
  open_inspector(kit ? "Load a kit" : "Load a sound preset", std::move(list));
}

void App::load_sound_preset(int track, const Track& sound, const std::string& name) {
  if (track < 0 || track >= int(project_.tracks.size())) return;
  Track t = project_.tracks[size_t(track)];
  copy_sound(sound, t);
  if (default_track_name(t.name)) t.name = name;  // a name chosen for the track stays
  if (!(t == project_.tracks[size_t(track)])) history_.change_track(track, t);
  message("Loaded \"" + name + "\"");
  listen(track);
}

void App::save_sound_preset(int track) {
  if (track < 0 || track >= int(project_.tracks.size()) || !has_sound_preset(project_.tracks[size_t(track)])) return;
  close_inspector();
  name_edit_ = true;
  name_sound_ = true;
  name_track_ = track;
  name_draft_ = project_.tracks[size_t(track)].name;
  name_cursor_ = int(name_draft_.size());
  invalidate_all();
}

bool App::write_sound_preset(int track, const std::string& name) {
  const Track& t = project_.tracks[size_t(track)];
  const bool kit = is_kit(t);
  const char* folder = kit ? kKitsFolder : kSoundsFolder;
  const std::string path = std::string(folder) + "/" + file_safe(name) + (kit ? ".twillkit" : ".twillsound");
  std::vector<uint8_t> existing;
  const std::vector<uint8_t> bytes = save_sound(t, name);
  if (p_.read_file(path.c_str(), existing) && existing != bytes &&
      !confirm_twice("overwrite preset", std::string("There's already a ") + (kit ? "kit" : "sound preset") + " called \"" + name +
                                             "\": press A again to replace it"))
    return false;
  p_.make_dir(folder);
  if (!p_.write_file(path.c_str(), bytes)) {
    message("Couldn't save " + path);
    return false;
  }
  message(std::string("Saved the ") + (kit ? "kit" : "sound preset") + " \"" + name + "\"");
  return true;
}

void App::open_about() {
  auto row = [](const char* label, std::string value) {
    return InspectorField{label, [value] { return value; }, nullptr};
  };
  std::vector<InspectorField> fields;
  fields.push_back(row("Version", TWILL_VERSION));
  fields.push_back(row("Build", TWILL_COMMIT));
  fields.push_back(row("Built", TWILL_BUILD_DATE));
  const AudioInfo ai = p_.audio_info();
  fields.push_back(row("Audio", std::to_string(ai.sample_rate) + " Hz, " + std::to_string(ai.block_frames) + " frames"));
  // Live: how long the audio takes to make, as a share of the time it has.
  fields.push_back({"Audio load", [this] { return load_text(); }, nullptr});
  fields.push_back({"Samples", [this] {
                      char b[64];
                      if (p_.sample_budget())
                        std::snprintf(b, sizeof b, "%zu of %zu MB", loaded_sample_bytes() >> 20, p_.sample_budget() >> 20);
                      else
                        std::snprintf(b, sizeof b, "%zu MB", loaded_sample_bytes() >> 20);
                      return std::string(b);
                    },
                    nullptr});
  fields.push_back({"Since start", [this] {
                      char b[48];
                      std::snprintf(b, sizeof b, "highest %.0f%%, %u late", engine_->load_highest() * 100,
                                    unsigned(engine_->late_blocks()));
                      return std::string(b);
                    }, nullptr});
  fields.push_back(row("Screen", std::to_string(size_.w) + " x " + std::to_string(size_.h)));
  // Free software: the GPL asks an interactive program to say so, and that there's no warranty.
  fields.push_back(row("License", "GPL-3.0, no warranty"));
  fields.push_back(row("Factory kit", "CC0, public domain"));
  open_inspector("About Twill Studio", std::move(fields));
  inspector_live_ = true;
}

std::string App::load_text() {
  float peak = 0;
  for (float p : load_peaks_) peak = std::max(peak, p);
  char b[40];
  std::snprintf(b, sizeof b, "%.0f%%, peaks %.0f%%", engine_->load_average() * 100, peak * 100);
  return b;
}

void App::open_controls() {
  // Every button combination, in one place: the hint bar shows only what fits, which on a 640x480
  // screen is about four. Headings are rows with no value.
  static const char* const kRows[][2] = {
      {"EVERYWHERE", ""},
      {"Start", "play / stop"},
      {"L1 or R1 + Start", "play from cursor"},
      {"L2 / R2", "prev / next view"},
      {"Sel + Left / Right", "prev / next view"},
      {"Sel + B / A", "undo / redo"},
      {"Sel + Y / R1", "copy / paste"},
      {"Sel + X, or Menu", "settings"},
      {"Menu + Start", "quit"},
      {"ARRANGEMENT", ""},
      {"A", "new clip / select"},
      {"A", "on a track name: its sound"},
      {"A + Left / Right", "clip length"},
      {"B", "delete clip"},
      {"B + Left / Right", "move clip"},
      {"Y", "duplicate clip"},
      {"X", "open clip / panel"},
      {"L1 or R1 + D-pad", "zoom / page"},
      {"PIANO ROLL", ""},
      {"A", "add / select note"},
      {"A + Left / Right", "length"},
      {"A + Up / Down", "pitch"},
      {"B", "delete note"},
      {"B + D-pad", "move notes"},
      {"A or B + L1 + Left / Right", "fine"},
      {"A or B + R1 + Up / Down", "octave"},
      {"Y + D-pad", "select area"},
      {"Y + A", "select all"},
      {"X", "note / clip panel"},
      {"L1 or R1 + D-pad", "grid / page"},
      {"Sel + Up / Down", "notes / lane"},
      {"SOUND", ""},
      {"Up / Down", "choose"},
      {"Left / Right", "change"},
      {"A", "browse"},
      {"B", "reset"},
      {"Y", "listen"},
      {"X", "track settings"},
      {"Sel + Up / Down", "track"},
      {"Sel + Y", "learn a knob for it"},
      {"MIXER", ""},
      {"A + D-pad", "change"},
      {"B", "reset"},
      {"Y", "listen"},
      {"X", "effects"},
      {"Sel + Y", "learn a knob for it"},
      {"PANELS", ""},
      {"R1 + Left / Right", "bigger steps"},
      {"B or X", "close"},
  };
  std::vector<InspectorField> fields;
  for (const auto& r : kRows) {
    std::string label = r[0], value = r[1];
    // Where Menu is for quitting and sleeping (sndstation), the settings are on Select + X alone.
    if (p_.menu_quits() && label == "Sel + X, or Menu") label = "Sel + X";
    if (p_.menu_quits() && label == "Menu + Start") label = "Menu", value = "quit, sleep";
    else if (p_.select_start_quits() && label == "Menu + Start") label = "Sel or Menu + Start";  // both quit
    if (!value.empty()) label = key_name(label);  // on a keyboard: the keys
    InspectorField field{label, [value] { return value; }, nullptr};
    field.heading = value.empty();
    field.buttons = !field.heading;
    fields.push_back(std::move(field));
  }
  open_inspector("Controls", std::move(fields));
}

// The few moves to start with, in the player's buttons or keys; shown once at the first start and
// from Menu > Help. Labels are buttons only (key_name maps them), the words go in the values.
void App::open_quick_start() {
  const bool keys = keyboard_labels_;
  // Short: the panel is narrow on the handheld.
  const std::vector<std::pair<std::string, std::string>> rows = {
      {"L2 / R2", "other screens"},
      {"D-pad", "move; Up / Down: track"},
      {"A", "on a track name: sound"},
      {"Y", "in Sound: hear it"},
      {"Start", "play / stop"},
      {"Sel + B", "undo"},
      {"Sel + A", "redo"},
      {"Menu", "save, load, export"},
      {"Select", keys ? "Tab key" : "small button, left"},
  };
  std::vector<InspectorField> fields;
  for (const auto& r : rows) {
    if (keys && r.first == "Select") continue;  // where Select is only matters on the handheld
    const std::string value = r.second;
    InspectorField field{key_name(r.first), [value] { return value; }, nullptr};
    field.buttons = true;
    fields.push_back(std::move(field));
  }
  if (p_.computer()) {  // the mouse, zoom and Ctrl shortcuts: a page of their own
    InspectorField field{"F1", [] { return std::string("mouse and keys"); }, nullptr, [this] { open_pc_help(); }};
    field.buttons = true;
    fields.push_back(std::move(field));
  }
  open_inspector("Quick start", std::move(fields), "again: Menu > Help");
}

// --- On a computer: the mouse and keys, zoom, UI size ------------------------------------------

void App::open_pc_help() {
  // Labels are keys, drawn as keycaps ("Ctrl + S"); a heading has no value.
  static const char* const kRows[][2] = {
      {"MOUSE", ""},
      {"Click", "add a note; pick a clip"},
      {"Drag", "move it; its end: length"},
      {"Shift + drag", "select notes; pick clips"},
      {"Double-click", "delete a note; open a clip"},
      {"Right-click", "delete a note; clip menu"},
      {"Wheel", "scroll up and down"},
      {"Shift + wheel", "scroll sideways"},
      {"Ctrl + wheel", "zoom: wider, narrower"},
      {"Alt + wheel", "rows taller, shorter"},
      {"Middle-drag", "move the view about"},
      {"Track edge drag", "all tracks taller, shorter"},
      {"Rest the mouse", "what a setting is"},
      {"Drop a file", "song, .syx bank, .wav sample"},
      {"KEYS", ""},
      {"Space", "play / stop"},
      {"Home", "back to the start"},
      {"Ctrl + S", "save"},
      {"Ctrl + Z", "undo"},
      {"Ctrl + Y", "redo"},
      {"Ctrl + C", "copy"},
      {"Ctrl + V", "paste at the cursor"},
      {"Ctrl + X", "cut"},
      {"Ctrl + D", "duplicate"},
      {"Ctrl + A", "select all notes or clips"},
      {"Delete", "delete"},
      {"Ctrl + plus or minus", "zoom: wider, narrower"},
      {"Ctrl + Up or Down", "rows taller, shorter"},
      {"Ctrl + 0", "zoom back to normal"},
      {"Ctrl + Shift + plus or minus", "everything bigger, smaller"},
      {"F11", "full screen"},
      {"1 or 2", "other screens"},
      {"Esc", "menu"},
      {"Arrows", "move the cursor"},
      {"X or Z or S or A", "the handheld's A B X Y"},
  };
  std::vector<InspectorField> fields;
  for (const auto& r : kRows) {
    const std::string value = r[1];
    InspectorField field{r[0], [value] { return value; }, nullptr};
    field.heading = value.empty();
    field.buttons = !field.heading;
    fields.push_back(std::move(field));
  }
  open_inspector("Mouse and keys", std::move(fields), "F1: this page");
}

bool App::set_zoom(Zoom z, int step) {
  step = zoom_clamp(z, step);
  if (step == zoom_[int(z)]) return false;
  zoom_[int(z)] = step;
  static const char* const kZoomKeys[] = {"view.arrange_wide", "view.arrange_tall", "view.roll_wide", "view.roll_tall"};
  set_setting(kZoomKeys[int(z)], std::to_string(step));
  invalidate(content_);
  return true;
}

void App::set_ui_size(int percent) {
  bool known = false;
  for (int s : kUiSizes) known |= s == percent;
  if (!known || percent == ui_size_) return;
  ui_size_ = percent;
  scale_ = platform_scale_ * float(ui_size_) / 100;
  set_setting("ui.size", std::to_string(percent));
  size_ = Size{};  // laid out again at the next frame
  invalidate_all();
}

void App::step_ui_size(int by) {
  const int n = int(sizeof kUiSizes / sizeof kUiSizes[0]);
  int i = 0;
  while (i < n && kUiSizes[i] != ui_size_) ++i;
  i = std::max(0, std::min(n - 1, (i == n ? 2 : i) + by));
  set_ui_size(kUiSizes[i]);
  message("UI size " + std::to_string(ui_size_) + "%");
}

void App::command(Command c) {
  if (name_edit_) return;
  const bool roll = view_ == View::PianoRoll, arrange = view_ == View::Arrangement;
  // Shortcuts for the view's contents wait while a panel is open; the rest work anywhere.
  const bool view_free = !inspector_open() && !notice_open();
  auto step_ui = [this](int by) { step_ui_size(by); };
  // The mixer and the sound page have no zoom of their own: there, zooming is the UI size.
  const bool page_zoom = view_ == View::Mixer || view_ == View::Instrument;
  switch (c) {
    case Command::Save:
      if (save_project_file()) message("Saved \"" + project_.name + "\"");
      break;
    case Command::Undo:
      history_.end_gesture();
      message(history_.undo() ? "Undone" : "Nothing to undo");
      break;
    case Command::Redo:
      history_.end_gesture();
      message(history_.redo() ? "Redone" : "Nothing to redo");
      break;
    case Command::Copy:
    case Command::Paste:
      if (!view_free) break;
      history_.end_gesture();
      if (roll) c == Command::Copy ? roll_->copy() : roll_->paste();
      else if (arrange) c == Command::Copy ? arrangement_->copy() : arrangement_->paste();
      break;
    case Command::Duplicate:
      if (!view_free) break;
      history_.end_gesture();
      if (roll) roll_->duplicate();
      else if (arrange) arrangement_->duplicate_at_cursor();
      break;
    case Command::SelectAll:
      if (view_free && roll) roll_->select_all();
      else if (view_free && arrange) arrangement_->select_all();
      break;
    case Command::Wider:
    case Command::Narrower:
    case Command::Taller:
    case Command::Shorter: {
      if (!view_free) break;
      const bool tall = c == Command::Taller || c == Command::Shorter;
      const int by = c == Command::Wider || c == Command::Taller ? 1 : -1;
      if (page_zoom && !tall) step_ui(by);
      if (roll) roll_->zoom_by(tall, by);
      else if (arrange) arrangement_->zoom_by(tall, by);
      break;
    }
    case Command::ZoomReset:
      if (!view_free) break;
      if (page_zoom && ui_size_ != 100) {
        set_ui_size(100);
        message("UI size 100%");
      }
      if (roll) roll_->zoom_by(false, -zoom(Zoom::RollWide)), roll_->zoom_by(true, -zoom(Zoom::RollTall));
      else if (arrange) arrangement_->zoom_by(false, -zoom(Zoom::ArrangeWide)), arrangement_->zoom_by(true, -zoom(Zoom::ArrangeTall));
      break;
    case Command::Home:
      if (!view_free) break;
      if (roll) roll_->go_home();
      else if (arrange) arrangement_->go_home();
      // Playing: on from the start too (the clip's in the roll, the song's elsewhere).
      if (engine_->playing() && (roll || arrange)) {
        play_from(roll ? roll_->cursor_song_position() : arrangement_->cursor_song_position());
        invalidate(top_bar_);
      }
      break;
    case Command::Help:
      open_pc_help();
      break;
    case Command::UiBigger: step_ui(1); break;
    case Command::UiSmaller: step_ui(-1); break;
    case Command::EraseBack: break;  // the name editor's (see handle_name_edit)
    case Command::Cut:
      if (!view_free) break;
      history_.end_gesture();
      if (roll) roll_->cut();
      else if (arrange) arrangement_->cut();
      break;
  }
}

// The song: its name, and saving, loading and starting one.
void App::add_song_fields(std::vector<InspectorField>& fields) {
  fields.push_back({"Name", [this] { return project_.name; }, nullptr, [this] {
                      close_inspector();
                      name_edit_ = true;
                      name_sound_ = false;
                      name_track_ = -1;
                      name_draft_ = project_.name;
                      name_cursor_ = int(name_draft_.size());
                      invalidate_all();
                    }});
  fields.push_back({"New project", [] { return std::string("press A"); }, nullptr, [this] {
                      if (!confirm_discard("start a new project")) return;
                      new_project();
                      close_inspector();
                      message("New project");
                    }});
  fields.push_back({"Load", [] { return std::string("press A"); }, nullptr, [this] {
                      std::vector<Platform::DirEntry> entries;
                      p_.list_dir(kProjectsFolder, entries);
                      std::vector<InspectorField> list;
                      for (const auto& e : entries) {
                        if (e.is_dir || e.name.size() < 7 || e.name.compare(e.name.size() - 6, 6, ".twill") != 0) continue;
                        const std::string name = e.name.substr(0, e.name.size() - 6);
                        list.push_back({name, [] { return std::string(""); }, nullptr, [this, name] {
                                          if (!confirm_discard("load")) return;
                                          if (load_project_file(name)) {
                                            close_inspector();
                                            message("Loaded \"" + name + "\"");
                                          }
                                        }});
                      }
                      if (list.empty()) {
                        message("No saved projects yet");
                        return;
                      }
                      open_inspector("Load a project", std::move(list));
                    }});
  fields.push_back({"Save", [] { return std::string("press A"); }, nullptr, [this] {
                      if (save_project_file()) message("Saved \"" + project_.name + "\"");
                    }});
  if (can_sync())
    fields.push_back({"Get new songs", [] { return std::string("with the PC"); }, nullptr, [this] { start_sync(); }});
}

// --- Get new songs ---------------------------------------------------------------------------

std::map<std::string, uint64_t> App::project_fingerprints() {
  std::map<std::string, uint64_t> out;
  std::vector<Platform::DirEntry> entries;
  p_.list_dir(kProjectsFolder, entries);
  std::vector<uint8_t> bytes;
  for (const auto& e : entries) {
    if (e.is_dir || e.name.size() < 7 || e.name.compare(e.name.size() - 6, 6, ".twill") != 0) continue;
    uint64_t h = 1469598103934665603ull;  // FNV-1a
    if (p_.read_file((std::string(kProjectsFolder) + "/" + e.name).c_str(), bytes))
      for (uint8_t b : bytes) h = (h ^ b) * 1099511628211ull;
    out[e.name.substr(0, e.name.size() - 6)] = h;
  }
  return out;
}

void App::start_sync() {
  if (!sync_host_) return;
  if (sync_job_ && !sync_job_->finished()) {  // still going (its panel was closed while it stopped)
    open_sync_panel();
    return;
  }
  sync_job_.reset();
  if (engine_->playing()) start_or_stop();  // Syncthing's hashing and the music share the cores
  sync_song_ = file_safe(project_.name);
  sync_song_clean_ = !has_unsaved_changes();
  sync_before_ = project_fingerprints();
  sync_result_.clear();
  sync_reported_ = false;
  sync_job_ = std::make_unique<SyncJob>(*sync_host_, sync_host_->resolve(p_.sync_folder()));
  if (p_.sync_threaded()) sync_job_->start_thread();
  p_.log("get new songs: started (%s)", p_.sync_folder().c_str());
  open_sync_panel();
}

void App::open_sync_panel() {
  std::vector<InspectorField> fields;
  fields.push_back({"Now", [this] { return sync_result_.empty() ? sync_step_text() : std::string("finished"); }, nullptr});
  fields.push_back({"Result", [this] { return sync_result_.empty() ? std::string("...") : sync_result_; }, nullptr});
  if (!sync_song_clean_)
    fields.push_back({"This song", [] { return std::string("not saved: stays here (Menu > Save)"); }, nullptr});
  open_inspector("Get new songs", std::move(fields), "B: stop");
  inspector_live_ = true;
  sync_panel_ = true;
}

std::string App::sync_step_text() const {
  if (!sync_job_) return "";
  const SyncJob::Status s = sync_job_->status();
  char buf[96];
  switch (s.phase) {
    case SyncJob::Phase::Checking: return "Checking Wi-Fi and Syncthing";
    case SyncJob::Phase::Starting:
      std::snprintf(buf, sizeof buf, "Starting Syncthing (%d s)", int(s.waited_s));
      return buf;
    case SyncJob::Phase::WaitingForPC:
      std::snprintf(buf, sizeof buf, "Waiting for the PC (%d s of %d)", int(s.waited_s), int(SyncJob::kPCWait));
      return buf;
    case SyncJob::Phase::Fetching:
      if (!s.connected) return "The PC went away: waiting";
      if (s.folder.need_files > 0 || s.folder.need_bytes > 0) {
        std::snprintf(buf, sizeof buf, "Getting %lld file%s (%.1f MB)", s.folder.need_files, s.folder.need_files == 1 ? "" : "s",
                      double(s.folder.need_bytes) / 1e6);
        return buf;
      }
      if (s.pc.need_items > 0 || s.pc.need_bytes > 0) {
        std::snprintf(buf, sizeof buf, "Sending %lld file%s to the PC", s.pc.need_items, s.pc.need_items == 1 ? "" : "s");
        return buf;
      }
      if (s.pc_wait_left_s > 0) {
        std::snprintf(buf, sizeof buf, "Connected: checking for changes (%d s)", s.pc_wait_left_s);
        return buf;
      }
      return "Connected: up to date";
    case SyncJob::Phase::Stopping: return "Stopping Syncthing";
    case SyncJob::Phase::Finished: return "finished";
  }
  return "";
}

void App::poll_sync() {
  if (!sync_job_ || sync_reported_ || !sync_job_->finished()) return;
  sync_reported_ = true;
  const SyncJob::Status s = sync_job_->status();
  p_.log("get new songs: %s%s%s (connected after %.0f s)", s.outcome == SyncJob::Outcome::Done ? "done" : sync_outcome_text(s.outcome),
         s.detail.empty() ? "" : ": ", s.detail.c_str(), s.connect_s);
  if (s.outcome != SyncJob::Outcome::Done) {
    sync_result_ = sync_outcome_text(s.outcome);
  } else {
    // What came: songs new or changed in projects/, and Syncthing's copies of a song changed on both
    // sides ("Name.sync-conflict-<date>-<time>-<device>"), which Load lists beside it.
    const std::map<std::string, uint64_t> after = project_fingerprints();
    int added = 0, changed = 0, conflicts = 0;
    for (const auto& [name, hash] : after) {
      const auto was = sync_before_.find(name);
      if (was == sync_before_.end()) {
        if (name.find(".sync-conflict-") != std::string::npos) ++conflicts;
        else ++added;
      } else if (was->second != hash) {
        ++changed;
      }
    }
    if (!added && !changed && !conflicts) {
      sync_result_ = "Up to date: nothing new from the PC";
    } else {
      sync_result_ = "Done: " + std::to_string(added) + (added == 1 ? " new song, " : " new songs, ") + std::to_string(changed) + " changed";
      if (conflicts) sync_result_ += ", " + std::to_string(conflicts) + (conflicts == 1 ? " conflict copy" : " conflict copies");
    }
    // The open song, changed on the PC: loaded again if nothing here was unsaved; else left as it is.
    const auto now = after.find(sync_song_);
    const auto was = sync_before_.find(sync_song_);
    if (now != after.end() && was != sync_before_.end() && now->second != was->second) {
      if (sync_song_clean_ && load_project_file(sync_song_)) {
        sync_result_ += "; \"" + sync_song_ + "\" loaded again";
      } else if (!sync_song_clean_) {
        sync_result_ += "; \"" + sync_song_ + "\" changed on the PC: Load it to see it";
      }
    }
  }
  message(sync_result_, 6);
  invalidate_all();
}

// Getting the music out: the song, or each track, as WAV files.
void App::add_render_fields(std::vector<InspectorField>& fields) {
  fields.push_back({"Render to WAV", [] { return std::string("press A"); }, nullptr, [this] {
                      message("Rendering...");
                      if (render_song_to_wav()) message("Saved renders/" + file_safe(project_.name) + ".wav");
                    }});
  fields.push_back({"Render stems", [] { return std::string("press A"); }, nullptr, [this] {
                      message("Rendering stems...");
                      const int n = render_stems();
                      if (n > 0) message("Saved " + std::to_string(n) + " stems to renders/" + file_safe(project_.name) + " stems");
                      else message("No tracks to render");
                    }});
  // The notes rather than the sound, for a DAW on a computer (Ableton, Cubase...).
  fields.push_back({"Render MIDI file", [] { return std::string("press A"); }, nullptr, [this] {
                      const std::string path = render_midi_file();
                      if (!path.empty()) message("Saved " + path);
                    }});
}

std::string App::render_midi_file() {
  const std::vector<uint8_t> file = make_midi_file(project_, p_.max_tracks());
  if (file.empty()) {
    message("No notes in the arrangement to export");
    return std::string();
  }
  p_.make_dir(kRendersFolder);
  const std::string path = std::string(kRendersFolder) + "/" + file_safe(project_.name) + ".mid";
  if (!p_.write_file(path.c_str(), file)) {
    message("Couldn't write " + path);
    return std::string();
  }
  return path;
}

// MIDI: recording from a keyboard, the clock, and the devices connected.
void App::add_output_boost_field(std::vector<InspectorField>& fields) {
  // Louder playback on a device that plays quietly; renders stay as mixed.
  fields.push_back({"Output boost",
                    [this] { return boost_db_ ? "+" + std::to_string(boost_db_) + " dB" : std::string("Off"); },
                    [this](int step, bool) { set_output_boost_db(boost_db_ + 3 * step); }});
}

void App::add_battery_field(std::vector<InspectorField>& fields) {
  // Only where the system has a battery to read: the readout is the charge, in the top bar. Once
  // it's on, the row stays, so it can be turned off even if the battery can't be read just now.
  if (!battery_shown_ && !p_.power_info().present) return;
  fields.push_back({"Battery", [this] { return std::string(battery_shown_ ? "Percent" : "Off"); },
                    [this](int, bool) { set_battery_shown(!battery_shown_); }});
}

void App::add_midi_fields(std::vector<InspectorField>& fields) {
  // While on and playing, notes from a MIDI keyboard are recorded into the open clip ("Rec" on top).
  fields.push_back({"Record from MIDI", [this] { return std::string(recording_ ? "On" : "Off"); },
                    [this](int, bool) { toggle_recording(); }, [this] { toggle_recording(); }});
  fields.push_back({"MIDI clock",
                    [this] {
                      static const char* const names[] = {"Off", "Send", "Follow"};
                      return std::string(names[int(project_.midi_clock)]);
                    },
                    [this](int step, bool) {
                      // A setting, not an undoable edit.
                      project_.midi_clock = MidiClock((int(project_.midi_clock) + step + 3) % 3);
                      ++transport_changes_;  // the engine sends clock or not
                      saved_revision_ = ~0ull;
                      last_edit_us_ = p_.micros();
                    }});
  fields.push_back({"MIDI devices", [this] { return p_.midi() ? p_.midi()->describe() : std::string("none"); }, nullptr});
  // A controller's knobs, faders and buttons (AppMidiControls.cpp): the app's, not the song's.
  fields.push_back({kSetupTitle, [] { return std::string(); }, nullptr, [this] { open_controller_setup(); }});
  fields.push_back({"Controls learned",
                    [this] {
                      int n = 0;  // a knob's ignored twin isn't one
                      for (const MidiMapping& m : midi_map_.list)
                        n += !(m.target.kind == MidiTarget::Action && m.target.action == MidiAction::Ignore);
                      return std::to_string(n);
                    },
                    nullptr});
  fields.push_back({"Forget learned controls", [] { return std::string(); }, nullptr, [this] {
                      if (!confirm_twice("forget controls", "Press A again to forget every learned control")) return;
                      refresh_midi_map();
                      midi_map_ = MidiMap::defaults();
                      pickups_.assign(midi_map_.list.size(), Pickup{});
                      save_midi_map();
                      invalidate_all();
                      message("Learned controls forgotten (the mod wheel is on the cutoff again)", 3);
                    }});
}

bool App::has_unsaved_changes() {
  std::vector<uint8_t> on_disk;
  const std::string path = std::string(kProjectsFolder) + "/" + file_safe(project_.name) + ".twill";
  if (!p_.read_file(path.c_str(), on_disk)) return true;
#if TWILL_PLUGINS
  capture_plugin_states();
#endif
  return on_disk != save_project(project_);
}

bool App::confirm_discard(const char* what) {
  if (!has_unsaved_changes()) return true;
  return confirm_twice(what, std::string("Unsaved changes: press A again to ") + what);
}

void App::ask_quit() {
  // Nothing is lost by quitting (the song is autosaved), but a stray A shouldn't stop the music.
  if (confirm_twice("quit", "Press A again to quit")) quit_ = true;
}

bool App::confirm_twice(const char* what, const std::string& prompt) {
  const uint64_t now = p_.micros();
  if (confirm_what_ == what && now < confirm_until_us_) {
    confirm_what_.clear();
    return true;
  }
  confirm_what_ = what;
  confirm_until_us_ = now + 4000000;
  message(prompt);
  return false;
}

bool App::save_project_file() {
  p_.make_dir(kProjectsFolder);
#if TWILL_PLUGINS
  capture_plugin_states();
#endif
  const std::string path = std::string(kProjectsFolder) + "/" + file_safe(project_.name) + ".twill";
  if (!p_.write_file(path.c_str(), save_project(project_))) {
    message("Couldn't save " + path);
    return false;
  }
  return true;
}

void App::replace_project(Project p) {
  engine_->stop();
  reset_live_midi();  // another song: no pedal or bend carried over
#if TWILL_PLUGINS
  retire_plugins();  // its slots name other plugins in the new song
#endif
  project_ = std::move(p);
  history_.clear();
  open_.assign(project_.tracks.size(), Placement{});
  track_ = 0;
  validate_open_clips();
  check_soundfonts();  // before the engine asks for its presets: one that's back is loaded afresh
  sync_engine();
  invalidate_all();
}

bool App::load_project_file(const std::string& name) {
  std::vector<uint8_t> bytes;
  const std::string path = std::string(kProjectsFolder) + "/" + name + ".twill";
  Project p;
  std::string error;
  if (!p_.read_file(path.c_str(), bytes) || !load_project(bytes.data(), bytes.size(), p, error) || p.tracks.empty()) {
    message(error.empty() ? "Couldn't read " + path : "Couldn't load: " + error);
    return false;
  }
  replace_project(std::move(p));
  return true;
}

void App::new_project() {
  Project p;
  p.name = auto_names_ ? fresh_song_name() : "Untitled";
  p.loop = false;
  // Track 1 is the factory drum kit; the rest are macro oscillators set up for parts, and named for
  // them: virtual analog (bass), wavetable (chords), formant (lead), plucked string, string machine
  // (pad), two-op FM (keys), analog + filter.
  p.tracks.push_back(factory_kit_track());
  const int engines[7] = {8, 13, 11, 19, 6, 10, 0};
  const int voices[7] = {1, 3, 1, 3, 3, 3, 1};
  const char* names[7] = {"Bass", "Chords", "Lead", "Pluck", "Pad", "Keys", "Synth"};
  for (int i = 0; i < 7 && i + 1 < p_.max_tracks(); ++i) {
    Track t;
    t.name = names[i];
    t.colour = uint32_t(i + 1);
    t.macro.engine = engines[i];
    t.voices = voices[i];
    p.tracks.push_back(t);
  }
  replace_project(std::move(p));
}

std::vector<float> App::render_offline(const Project& song, bool master) {
  // Offline, on a separate engine: the whole song once, plus a few seconds for tails.
  const Tick end = std::max<Tick>(song.bar_ticks(), song.song_end());
  Project p = song;
  p.loop = false;
  // Its presets loaded first: the render doesn't wait for the background.
  for (const Track& t : p.tracks)
    if (t.instrument == InstrumentType::Sampler && t.sampler.mode == SamplerMode::Multi && !t.sampler.preset.empty())
      load_multisample(t.sampler.preset);
  finish_loading();
#if TWILL_PLUGINS
  // Plugins of its own: the live ones play on the audio thread. Each starts from the live one's
  // state now (else the song's), by slot.
  std::map<uint32_t, std::unique_ptr<PluginInstance>> offline;
  if (PluginHost* host = p_.plugins())
    for (const Track& t : p.tracks) {
      if (t.instrument != InstrumentType::Plugin || t.plugin.id.empty() || offline.count(t.plugin.slot)) continue;
      std::string err;
      std::unique_ptr<PluginInstance> inst = host->load(t.plugin.id, t.plugin.path, Engine::kSampleRate, err);
      if (!inst) {
        p_.log("render: %s: %s", t.plugin.name.c_str(), err.c_str());
        continue;
      }
      std::vector<uint8_t> state = t.plugin.state;
      auto live = plugins_.find(t.plugin.slot);
      if (live != plugins_.end() && live->second.id == t.plugin.id) live->second.inst->save_state(state);
      if (!state.empty()) inst->load_state(state);
      offline[t.plugin.slot] = std::move(inst);
    }
#endif
  Engine e(std::max(16, p_.max_voices()));
  e.set_master_bypass(!master);
  e.submit(build_snapshot(p, p_.max_tracks(), 1, [this](const std::string& path) { return load_sample(path).get(); },
                                 [this](const std::string& path) { return load_multisample(path); }
#if TWILL_PLUGINS
                                 , [&offline](const Track& t) -> PluginInstance* {
                                   auto it = offline.find(t.plugin.slot);
                                   return it == offline.end() ? nullptr : it->second.get();
                                 }
#endif
                                 , [this](const std::string& path) { return load_fm_bank(path); }
                                 ));
  e.locate(0);
  e.play();
  const double seconds = end / double(kTicksPerQuarter) * 60.0 / p.tempo + 3.0;
  const int frames = int(seconds * Engine::kSampleRate);
  std::vector<float> out(size_t(frames) * 2);
  for (int pos = 0; pos < frames; pos += 256) e.render(&out[size_t(pos) * 2], std::min(256, frames - pos));
  return out;
}

int App::render_stems() {
  const int n = std::min(int(project_.tracks.size()), p_.max_tracks());
  bool any_solo = false;
  for (int i = 0; i < n; ++i) any_solo |= project_.tracks[size_t(i)].solo;
  const std::string folder = std::string(kRendersFolder) + "/" + file_safe(project_.name) + " stems";
  int written = 0;
  for (int k = 0; k < n; ++k) {
    const Track& t = project_.tracks[size_t(k)];
    // Only what the mix plays: not muted (or left out by a solo), with clips, and making sound.
    if (t.mute || (any_solo && !t.solo) || t.arrangement.empty() || t.instrument == InstrumentType::MidiOut) continue;
    Project p = project_;
    for (int i = 0; i < int(p.tracks.size()); ++i) {
      p.tracks[size_t(i)].solo = false;
      p.tracks[size_t(i)].mute = i != k;
    }
    const std::vector<float> out = render_offline(p, false);
    if (written == 0) p_.make_dir(folder.c_str());
    char num[8];
    std::snprintf(num, sizeof num, "%02d ", k + 1);
    const std::string path = folder + "/" + num + file_safe(t.name) + ".wav";
    if (!p_.write_file(path.c_str(), encode_wav_float(out.data(), int(out.size() / 2)))) {
      message("Couldn't write " + path);
      return written;
    }
    ++written;
  }
  return written;
}

bool App::render_song_to_wav() {
  const std::vector<float> out = render_offline(project_, true);
  const int frames = int(out.size() / 2);
  p_.make_dir(kRendersFolder);
  const std::string path = std::string(kRendersFolder) + "/" + file_safe(project_.name) + ".wav";
  if (!p_.write_file(path.c_str(), encode_wav16(out.data(), frames))) {
    message("Couldn't write " + path);
    return false;
  }
  return true;
}

void App::handle_midi() {
  MidiPort* port = p_.midi();
  if (!port) return;
  // Notes from the keyboard: play the current track, and record them if armed and playing.
  std::vector<MidiMessage> in;
  port->poll(in);
  if (!in.empty()) last_midi_in_us_ = p_.micros();
  const Placement* pl = open_placement();
  Clip* clip = open_clip();
  auto clip_time = [&]() -> Tick {
    const Tick pos = engine_->position();
    if (!pl || !clip || clip->length <= 0 || pos < pl->start || pos >= pl->start + pl->length) return -1;
    return (pos - pl->start + pl->offset) % clip->length;
  };
  const Tick q = kTicksPerQuarter / 4;  // recorded notes snap to 1/16
  const Track* cur = track_ < int(project_.tracks.size()) ? &project_.tracks[size_t(track_)] : nullptr;
  const bool to_midi_out = cur && cur->instrument == InstrumentType::MidiOut;
  // While a sample is being recorded, the keys are for the instrument being sampled (a USB synth is
  // often its MIDI input too): not played on the track, nor recorded into its clip.
  const bool sampling = view_ == View::Instrument && instrument_->recorder_open();
  // Learn and the controller setup end when their time is up, or the setup's panel is closed.
  if (learning_midi() && p_.micros() > learn_until_us_) {
    learn_ = MidiTarget{};
    message("No knob moved: nothing learned", 2);
  }
  if (setup_step_ >= 0 && (!inspector_open() || inspector_title_ != kSetupTitle)) setup_step_ = -1;
  // midimap.txt learned on the other device arrives by Syncthing: read again when it changes.
  if (p_.micros() - midi_map_checked_us_ > 3000000) refresh_midi_map();
  for (MidiMessage m : in) {
    // Clock, start, continue, stop and song position: followed if the project says so.
    if (m.status >= 0xF8 || m.status == 0xF2) {
      if (project_.midi_clock != MidiClock::Follow) continue;
      if (m.time_us == 0) m.time_us = midi_now_us();
      const ClockFollower::Action a = clock_in_.feed(m);
      if (a.kind == ClockFollower::Action::Play) {
        if (a.from_start) play_from(view_ == View::PianoRoll && pl ? pl->start : 0);
        else engine_->play();
      } else if (a.kind == ClockFollower::Action::Stop) {
        engine_->stop();
      } else if (a.kind == ClockFollower::Action::Locate) {
        engine_->locate(a.position);
      }
      if (a.kind != ClockFollower::Action::None) invalidate(top_bar_);
      continue;
    }
    // A controller's knobs, faders, buttons, pedal and pitch wheel (AppMidiControls.cpp).
    if (m.type() == 0xB0 || m.type() == 0x90 || m.type() == 0x80 || m.type() == 0xE0) {
      last_in_ = m;
      have_last_in_ = true;
    }
    if (take_twin(m)) continue;
    if (setup_step_ >= 0 && setup_feed(m)) continue;
    if (learning_midi() && learn_feed(m)) continue;
    if (m.type() == 0xE0 || (m.type() == 0xB0 && m.data1 == 64)) {
      midi_live(m, to_midi_out);
      continue;
    }
    if (midi_control(m)) continue;
    if (m.type() == 0xB0 && (m.data1 == 120 || m.data1 == 123) && m.data2 == 0) {  // all sound / notes off
      reset_live_midi();
      if (to_midi_out) port->send_except(MidiMessage{uint8_t(0xB0 | (cur->midi_channel & 15)), m.data1, m.data2}, m.source);
      continue;
    }
    if (m.type() == 0xB0) {  // a control nothing has learned: on to a MIDI Out track's synth
      if (to_midi_out) port->send_except(MidiMessage{uint8_t(0xB0 | (cur->midi_channel & 15)), m.data1, m.data2}, m.source);
      continue;
    }
    if (m.is_note_on() && sampling) continue;
    if (m.is_note_on()) {
      keys_channel_ = m.channel();  // a key: the setup tells a button's note from one by its channel
      if (to_midi_out) {
        // A MIDI Out track: the note goes on to its channel, but not back to the device it came
        // from, which plays its own keys (and might echo, which would loop).
        const uint8_t ch = uint8_t(cur->midi_channel & 15);
        port->send_except(MidiMessage{uint8_t(0x90 | ch), m.data1, m.data2}, m.source);
        live_out_[m.data1 & 127] = LiveOut{int8_t(ch), m.source};
      } else {
        if (pedal_held_[m.data1 & 127] >= 0) {  // still sounding from the pedal: struck again
          engine_->live_note(pedal_held_[m.data1 & 127], m.data1, 0);
          pedal_held_[m.data1 & 127] = -1;
        }
        engine_->live_note(track_, m.data1, m.data2);
      }
      const Tick ct = clip_time();
      if (recording_ && engine_->playing() && ct >= 0) {
        Note n;
        n.start = std::min(clip->length - q, (ct + q / 2) / q * q);
        n.length = q;
        n.pitch = m.data1;
        n.velocity = m.data2;
        if (uint32_t id = history_.add_note(clip->id, n)) held_notes_.push_back(HeldNote{m.data1, id, n.start});
      }
    } else if (m.is_note_off()) {
      LiveOut& out = live_out_[m.data1 & 127];
      if (out.channel >= 0) {  // ends where it started, even if the track has changed since
        port->send_except(MidiMessage{uint8_t(0x80 | out.channel), m.data1, 0}, out.source);
        out.channel = -1;
      } else if (sustain_) {
        pedal_held_[m.data1 & 127] = int8_t(track_);  // sounds on until the pedal comes up
      } else {
        engine_->live_note(track_, m.data1, 0);
      }
      for (size_t i = 0; i < held_notes_.size(); ++i) {
        if (held_notes_[i].pitch != m.data1) continue;
        const HeldNote h = held_notes_[i];
        held_notes_.erase(held_notes_.begin() + long(i));
        clip = open_clip();
        const Note* n = clip ? clip->find(h.note_id) : nullptr;
        const Tick ct = clip_time();
        if (!n || ct < 0) break;
        Note copy = *n;
        const Tick len = ct >= h.start ? ct - h.start : clip->length - h.start;  // past the loop point: to the end
        copy.length = std::max(q, std::min(clip->length - h.start, (len + q / 2) / q * q));
        history_.change_note(clip->id, copy);
        break;
      }
    }
  }
  if (pedal_release_) pedal_up();  // the rest of a pedalled run
  // The pitch wheel bends the current track: another track chosen, the bend goes with it.
  if (bend_track_ >= 0 && bend_track_ != track_) {
    engine_->set_live_bend(bend_track_, 0);
    bend_track_ = bend_ != 0 ? track_ : -1;
    if (bend_track_ >= 0) engine_->set_live_bend(bend_track_, bend_);
  }
  if (setup_step_ >= 0 && !in.empty()) invalidate(inspector_rect_);
  follow_clock();
  // MIDI out (notes on MIDI Out tracks, and clock) comes from the engine, stamped to the sample.
  // With simulated time (tests) it goes straight out here; otherwise MidiSender's thread sends it.
  if (!p_.real_time() && midi_sender_) midi_sender_->pump(INT64_MAX);
}

int64_t App::midi_now_us() const {
  return p_.real_time() ? MidiSender::now_us() : int64_t(p_.micros());
}

void App::follow_clock() {
  if (project_.midi_clock != MidiClock::Follow) {
    if (tempo_override_ != 0) engine_->set_tempo_override(0);
    tempo_override_ = 0;
    clock_in_.reset();
    return;
  }
  if (!clock_in_.has_tempo()) return;
  double bpm = clock_in_.bpm();
  if (clock_in_.running() && engine_->playing()) {
    // Where the engine is, as heard (its count is from the latest callback, on average half a
    // block old, and reaches the speaker after the output latency), against the master.
    const double beats_per_frame = bpm / 60.0 / Engine::kSampleRate;
    const double engine_beats = engine_->elapsed_ticks() / kTicksPerQuarter +
                                (0.5 * block_frames_ - output_latency_) * beats_per_frame;
    const double error = engine_beats - clock_in_.beats_at(midi_now_us());
    phase_error_ += (error - phase_error_) * 0.2;
    // Ahead: a little slower; behind: a little faster (at most 3%), closing the gap in about a second.
    bpm *= 1 - std::max(-0.03, std::min(0.03, phase_error_ * 0.5));
  } else {
    phase_error_ = 0;
  }
  if (std::fabs(bpm - tempo_override_) > 1e-4 * bpm) {
    tempo_override_ = bpm;
    engine_->set_tempo_override(bpm);
    invalidate(top_bar_);
  }
}

void App::handle_name_edit() {
  const InputTracker& in = input_;
  const int n = int(sizeof kNameChars) - 1;
  // A computer keyboard types the name: letters go in at the cursor, Backspace takes the one before.
  for (; erase_back_ > 0; --erase_back_)
    if (name_cursor_ > 0) name_draft_.erase(size_t(--name_cursor_), 1);
  for (char t : typed_)
    if (t != 0 && std::strchr(kNameChars, t) && name_cursor_ < 31) {
      if (name_cursor_ > int(name_draft_.size())) name_draft_.resize(size_t(name_cursor_), ' ');
      name_draft_.insert(size_t(name_cursor_++), 1, t);
      if (name_draft_.size() > 32) name_draft_.resize(32);
    }
  typed_.clear();
  if (name_cursor_ >= int(name_draft_.size())) name_draft_.resize(size_t(name_cursor_) + 1, ' ');
  char& ch = name_draft_[size_t(name_cursor_)];
  int idx = 0;
  while (idx < n && kNameChars[idx] != ch) ++idx;
  const int step = in.pressed_or_repeat(kUp) ? 1 : in.pressed_or_repeat(kDown) ? -1 : 0;
  if (step) ch = kNameChars[(idx + step * (in.held(kR) ? 10 : 1) + 10 * n) % n];
  if (in.pressed_or_repeat(kRight) && name_cursor_ < 31) ++name_cursor_;
  if (in.pressed_or_repeat(kLeft) && name_cursor_ > 0) --name_cursor_;
  if (in.pressed(kY)) name_draft_.erase(size_t(name_cursor_), 1);  // delete the character
  const bool track = name_track_ >= 0 && name_track_ < int(project_.tracks.size());
  if (in.pressed(kX)) {  // a song: a made-up name; a track: the next part name
    std::string draft = name_draft_;
    while (!draft.empty() && draft.back() == ' ') draft.pop_back();
    name_draft_ = track ? next_role_name(draft, 1) : fresh_song_name();
    name_cursor_ = int(name_draft_.size());
  }
  if (in.pressed(kA) || in.pressed(kB)) {
    if (in.pressed(kA)) {
      std::string name = name_draft_;
      while (!name.empty() && name.back() == ' ') name.pop_back();
      while (!name.empty() && name.front() == ' ') name.erase(name.begin());
      if (!name.empty() && track && name_sound_) {
        if (!write_sound_preset(name_track_, name)) {
          invalidate_all();
          return;  // asked before replacing one: the editor stays open
        }
      } else if (!name.empty() && track) {
        Track t = project_.tracks[size_t(name_track_)];
        if (t.name != name) {
          t.name = name;
          history_.change_track(name_track_, t);
        }
      } else if (!name.empty()) {
        project_.name = name;  // a song's name isn't an undoable edit
        ++transport_changes_;
        last_edit_us_ = p_.micros();
        saved_revision_ = ~0ull;  // autosave the new name
      }
    }
    name_edit_ = false;
    if (track && !name_sound_) arrangement_->open_track_settings(name_track_, 0);  // back to the panel, on the Name row
    name_sound_ = false;
  }
  invalidate_all();
}

const std::vector<std::string>& App::role_names() {
  static const std::vector<std::string> names = {
      "Drums", "Kick",  "Snare", "Hats",    "Perc",  "Bass",  "Sub",   "Chords", "Keys", "Piano",
      "Organ", "Pad",   "Strings", "Lead",  "Pluck", "Arp",   "Rep",   "Bells",  "Brass", "Vox",
      "Choir",
      "Synth", "Drone", "Noise", "FX",
  };
  return names;
}

std::string App::next_role_name(const std::string& name, int step) {
  const auto& names = role_names();
  const int n = int(names.size());
  int at = -1;
  for (int i = 0; i < n; ++i)
    if (caps(names[size_t(i)]) == caps(name)) at = i;
  // A name not in the list starts the list from its beginning (or, going back, its end).
  const int next = at < 0 ? (step > 0 ? 0 : n - 1) : (at + step + n) % n;
  return names[size_t(next)];
}

void App::step_track_name(int track, int step) {
  if (track < 0 || track >= int(project_.tracks.size())) return;
  Track t = project_.tracks[size_t(track)];
  t.name = next_role_name(t.name, step);
  history_.change_track(track, t);
}

void App::edit_track_name(int track) {
  if (track < 0 || track >= int(project_.tracks.size())) return;
  close_inspector();
  name_edit_ = true;
  name_sound_ = false;
  name_track_ = track;
  name_draft_ = project_.tracks[size_t(track)].name;
  name_cursor_ = int(name_draft_.size());
  invalidate_all();
}

void App::draw_name_edit(Canvas& c) {
  const Rect r = inspector_rect_;
  const bool track = name_track_ >= 0;
  const bool kit = name_sound_ && name_track_ < int(project_.tracks.size()) && is_kit(project_.tracks[size_t(name_track_)]);
  draw_panel_frame(c, name_sound_ ? (kit ? "SAVE THE KIT AS" : "SAVE THE SOUND PRESET AS") : track ? "TRACK NAME" : "PROJECT NAME");
  const Font& f = Font::get(FontFace::Regular, u(kPanelText));
  const Font& big = Font::get(FontFace::SemiBold, u(20));
  const Font& faint = Font::get(FontFace::Regular, u(14));
  // The name as ordinary text. The letter being changed is in the cursor's colour on a tint,
  // with the letters Up and Down would give shown faintly above and below it, like a wheel.
  const int y = r.y + int(u(84));
  const int n = int(sizeof kNameChars) - 1;
  auto glyph = [&](int i) { return std::string(1, i < int(name_draft_.size()) ? name_draft_[size_t(i)] : ' '); };
  // A space (or the end of the name) still needs room to show where the cursor is.
  const float slot_min = big.measure("n");
  auto width = [&](int i) {
    const float w = big.measure(glyph(i).c_str());
    return i == name_cursor_ ? std::max(w, slot_min) : w;
  };
  const int count = std::max(int(name_draft_.size()), name_cursor_ + 1);
  float cursor_x = 0;
  for (int i = 0; i < name_cursor_; ++i) cursor_x += width(i);
  const float avail = float(r.w) - u(24);
  const float shift = std::max(0.0f, cursor_x + width(name_cursor_) - avail);  // long names scroll
  const Rect saved = c.clip();
  c.set_clip(saved.intersect(Rect{r.x + int(u(12)), r.y, int(avail), r.h}));
  float x = r.x + u(12) - shift;
  for (int i = 0; i < count; ++i) {
    const std::string g = glyph(i);
    const float w = width(i);
    if (i == name_cursor_) {
      // Tinted like a text selection, so even a space shows as a slot.
      c.fill(Rect{int(x), y - int(big.ascent()) - int(u(2)), std::max(2, int(w + 0.5f)), int(big.ascent()) + int(u(7))},
             theme_.selection_fill);
      const float gx = x + (w - big.measure(g.c_str())) / 2;
      c.text(big, gx, y, g.c_str(), theme_.cursor);
      // The wheel: what Up (above) and Down (below) would make it.
      int idx = 0;
      while (idx < n && kNameChars[idx] != g[0]) ++idx;
      for (int dir : {1, -1}) {
        const char ch = kNameChars[(idx + dir + n) % n];
        const char one[2] = {ch, 0};
        const char* str = ch == ' ' ? "space" : one;
        const float fx = x + (w - faint.measure(str)) / 2;
        c.text(faint, fx, dir > 0 ? y - int(u(26)) : y + int(u(26)), str, theme_.text_secondary);
      }
    } else {
      c.text(big, x, y, g.c_str(), theme_.text);
    }
    x += w;
  }
  c.set_clip(saved);
  int ty = y + int(u(56));
  // On a computer the name is typed (see Platform::set_typing), so the lines name the keys.
  const bool pc = p_.computer();
  for (const char* line :
       {pc ? "Type the name, or Up/Down: change letter" : "Up/Down: change letter", "Left/Right: move",
        pc ? "Backspace, Delete: erase" : "Y: delete letter",
        track ? (pc ? "Tab: next part name" : "X: next part name") : (pc ? "Tab: make up a name" : "X: make up a name"),
        pc ? "Enter: done   Esc: cancel" : "A: done   B: cancel"}) {
    c.text(f, r.x + u(12), ty, line, theme_.text_secondary);
    ty += int(u(20));
  }
}

// --- Settings --------------------------------------------------------------------------------

namespace {
constexpr const char* kSettingsName = "settings.txt";  // "key=value" lines
}  // namespace

void App::load_settings() {
  std::vector<uint8_t> bytes;
  if (!p_.read_file(kSettingsName, bytes)) return;
  const std::string text(bytes.begin(), bytes.end());
  size_t at = 0;
  while (at < text.size()) {
    size_t end = text.find('\n', at);
    if (end == std::string::npos) end = text.size();
    const std::string line = text.substr(at, end - at);
    if (line == "theme=dark") theme_ = Theme::dark_theme();
    if (line == "theme=light") theme_ = Theme::light();
    if (line == "names=auto") auto_names_ = true;
    if (line == "names=untitled") auto_names_ = false;
    if (line == "battery=on") battery_shown_ = true;
    if (line == "audio=safe") audio_pref_ = 1;
    if (line == "audio=low") audio_pref_ = 0;
    if (line == "quickstart=seen") quick_start_seen_ = true;
    if (line.rfind("boost=", 0) == 0) boost_db_ = std::max(0, std::min(12, std::atoi(line.c_str() + 6) / 3 * 3));
    const size_t eq = line.find('=');
    if ((line.rfind("rec.", 0) == 0 || line.rfind("view.", 0) == 0 || line.rfind("ui.", 0) == 0) && eq != std::string::npos)
      settings_more_[line.substr(0, eq)] = line.substr(eq + 1);
    at = end + 1;
  }
}

void App::save_settings() {
  const std::string text = std::string("theme=") + (theme_.dark ? "dark" : "light") + "\n" +
                           "names=" + (auto_names_ ? "auto" : "untitled") + "\n" +
                           (audio_pref_ < 0 ? "" : audio_pref_ ? "audio=safe\n" : "audio=low\n") +
                           (boost_db_ ? "boost=" + std::to_string(boost_db_) + "\n" : std::string()) +
                           (battery_shown_ ? "battery=on\n" : "") +
                           (quick_start_seen_ ? "quickstart=seen\n" : "");
  std::string more;
  for (const auto& kv : settings_more_) more += kv.first + "=" + kv.second + "\n";
  const std::string all = text + more;
  p_.write_file(kSettingsName, std::vector<uint8_t>(all.begin(), all.end()));
}

std::string App::setting(const std::string& key) const {
  auto it = settings_more_.find(key);
  return it == settings_more_.end() ? std::string() : it->second;
}

void App::set_setting(const std::string& key, const std::string& value) {
  if (setting(key) == value) return;
  // One line each: no line breaks in a value.
  std::string v = value;
  for (char& c : v)
    if (c == '\n' || c == '\r') c = ' ';
  settings_more_[key] = v;
  save_settings();
}

void App::set_sampling(bool on) {
  if (on == sampling_) return;
  sampling_ = on;
  invalidate(top_bar_);
}

void App::set_output_boost_db(int db) {
  boost_db_ = std::max(0, std::min(12, db / 3 * 3));
  engine_->set_output_boost_db(float(boost_db_));
  save_settings();
}

void App::set_battery_shown(bool on) {
  if (on == battery_shown_) return;
  battery_shown_ = on;
  battery_ = PowerInfo{};
  battery_poll_us_ = ~0ull;
  if (on) poll_battery(p_.micros());
  invalidate(top_bar_);
  save_settings();
}

std::string App::battery_label(const PowerInfo& info) {
  if (!info.present || info.percent < 0 || info.percent > 100) return std::string();
  return std::to_string(info.percent) + "%";
}

// The charge moves slowly, but a charger plugged in or out should show soon: asking every few
// seconds is cheap (a few reads of the kernel's files), and the top bar is redrawn only when what
// it shows has changed.
void App::poll_battery(uint64_t now) {
  if (!battery_shown_) return;
  if (battery_poll_us_ != ~0ull && now - battery_poll_us_ < kBatteryPollUs) return;
  battery_poll_us_ = now;
  const PowerInfo next = p_.power_info();
  if (next == battery_) return;
  battery_ = next;
  invalidate(top_bar_);
}

void App::set_auto_names(bool on) {
  auto_names_ = on;
  save_settings();
}

std::string App::fresh_song_name() {
  std::vector<Platform::DirEntry> saved;
  p_.list_dir(kProjectsFolder, saved);
  std::string name;
  for (int tries = 0; tries < 50; ++tries) {
    name = song_name(uint32_t(p_.micros()) ^ (++names_made_ * 0x632BE5ABu));
    bool taken = name == project_.name;
    for (const auto& e : saved) taken = taken || e.name == file_safe(name) + ".twill";
    if (!taken) break;
  }
  return name;
}

void App::set_dark_mode(bool on) {
  if (on == theme_.dark) return;
  theme_ = on ? Theme::dark_theme() : Theme::light();
  save_settings();
  invalidate_all();
}

// --- Sounds ---------------------------------------------------------------------------------

// The Engine row's list: the synth engines, then the sampler's four modes as engines of their own
// (one set of sampler settings underneath, so stepping between them keeps the sample and the pads),
// then MIDI out and, where the platform hosts any, Plugin.
namespace {
constexpr int kFirstSampler = PlaitsVoice::kNumEngines;
constexpr int kMidiOutSound = kFirstSampler + 4;
}  // namespace

int App::sound_index(const Track& t) {
  switch (t.instrument) {
    case InstrumentType::Macro: return t.macro.engine;
    case InstrumentType::Sampler: return kFirstSampler + std::min(3, int(t.sampler.mode));
    case InstrumentType::MidiOut: return kMidiOutSound;
#if TWILL_PLUGINS
    case InstrumentType::Plugin: return kMidiOutSound + 1;
#endif
  }
  return 0;
}

const char* App::sound_name(const Track& t) {
  switch (t.instrument) {
    case InstrumentType::Macro: return PlaitsVoice::engine_name(t.macro.engine);
    case InstrumentType::Sampler:
      switch (t.sampler.mode) {
        case SamplerMode::Single: return "Sampler";
        case SamplerMode::Slice: return "Slicer";
        case SamplerMode::Kit: return "Drum kit";
        case SamplerMode::Multi: return "Multisampler";
      }
      return "Sampler";
    case InstrumentType::MidiOut: return "MIDI out";
#if TWILL_PLUGINS
    case InstrumentType::Plugin: return "Plugin";
#endif
  }
  return "?";
}

std::string App::sound_label(const Track& t) {
  if (plays_fm_bank_file(t)) return "6-op FM: " + fm_bank_title(t.fm_bank);
  return sound_name(t);
}

std::string App::sound_summary(const Track& t) {
  if (t.instrument == InstrumentType::Sampler && t.sampler.mode == SamplerMode::Multi && is_sf2_ref(t.sampler.preset))
    return "SoundFont: " + preset_name(t.sampler.preset);
  const int patch = t.instrument == InstrumentType::Macro ? fm_patch_index(t) : -1;
  if (patch < 0) return sound_name(t);
  const uint8_t* bank = t.fm_bank.empty() ? nullptr : load_fm_bank(t.fm_bank);
  const std::string where = t.fm_bank.empty() ? "bank " + std::to_string(t.macro.engine - 1) : fm_bank_title(t.fm_bank);
  if (!bank) bank = plaits::fm_patches_table[t.macro.engine - 2];
  const std::string name = fm_voice_name(bank, patch);
  // The sound first, so a narrow column still shows it.
  return "DX7: " + (name.empty() ? "patch " + std::to_string(patch + 1) : name) + " (" + where + ")";
}

int App::next_sound(int from, int step) const {
#if TWILL_PLUGINS
  int i = (from + step + kNumSounds) % kNumSounds;
  // Plugin only where the platform hosts any: passed over otherwise.
  if (i == kMidiOutSound + 1 && !p_.plugins()) i = (i + (step < 0 ? -1 : 1) + kNumSounds) % kNumSounds;
  return i;
#else
  return (from + step + kNumSounds) % kNumSounds;
#endif
}

int App::presses_to_fm(const Track& t) const {
  const int from = sound_index(t);
  if (from >= 2 && from <= 4) return 0;
  for (int n = 1; n < kNumSounds; ++n) {
    int left = from, right = from;
    for (int k = 0; k < n; ++k) left = next_sound(left, -1), right = next_sound(right, 1);
    if (left >= 2 && left <= 4) return -n;
    if (right >= 2 && right <= 4) return n;
  }
  return 0;
}

void App::step_sound(int track, int step) {
  if (track < 0 || track >= int(project_.tracks.size())) return;
  Track t = project_.tracks[size_t(track)];
  // With a bank file the three six-op engines are one entry (they all play the file): step on from
  // its last engine going forward, from its first going back.
  const int from = plays_fm_bank_file(t) ? (step > 0 ? 4 : 2) : sound_index(t);
  const int i = next_sound(from, step);
  if (i < kFirstSampler) {
    t.instrument = InstrumentType::Macro;
    t.macro.engine = i;
  } else if (i < kMidiOutSound) {
    t.instrument = InstrumentType::Sampler;
    t.sampler.mode = SamplerMode(i - kFirstSampler);
    // A drum kit with no drums yet starts as the factory kit: sixteen silent pads say nothing.
    if (t.sampler.mode == SamplerMode::Kit &&
        std::all_of(std::begin(t.sampler.kit), std::end(t.sampler.kit), [](const KitSlot& k) { return k.sample.empty(); }))
      load_factory_kit(t.sampler);
  } else {
    t.instrument = InstrumentType::MidiOut;
#if TWILL_PLUGINS
    if (i == kMidiOutSound + 1) t.instrument = InstrumentType::Plugin;
#endif
  }
  history_.change_track(track, t);
  if (t.instrument == InstrumentType::MidiOut) return;
  // A kit's first drum (the kick), else middle C.
  audition(track, t.instrument == InstrumentType::Sampler && t.sampler.mode == SamplerMode::Kit ? kKitFirstNote : 60);
}

// --- Inspector ------------------------------------------------------------------------------

void App::open_inspector(std::string title, std::vector<InspectorField> fields, std::string note) {
  sync_panel_ = false;
  inspector_title_ = std::move(title);
  inspector_note_ = std::move(note);
  inspector_fields_ = std::move(fields);
  inspector_live_ = false;
  inspector_sel_ = 0;
  inspector_scroll_ = 0;
  while (inspector_sel_ + 1 < int(inspector_fields_.size()) && inspector_fields_[size_t(inspector_sel_)].heading)
    ++inspector_sel_;
  invalidate_all();
}

void App::select_inspector_row(int row) {
  if (inspector_fields_.empty()) return;
  inspector_sel_ = std::max(0, std::min(row, int(inspector_fields_.size()) - 1));
  invalidate_all();  // the panel's own drawing scrolls the row into view
}

void App::close_inspector() {
  menu_panel_ = false;
  // B on Get new songs' panel stops the job (Syncthing too, if it had started).
  if (sync_panel_ && sync_job_ && !sync_job_->finished()) sync_job_->cancel();
  sync_panel_ = false;
  if (inspector_fields_.empty()) return;
  inspector_fields_.clear();
  input_.consume_held();
  invalidate_all();
}

void App::handle_inspector() {
  const InputTracker& in = input_;
  if (in.pressed(kX) || in.pressed(kB)) {
    close_inspector();
    return;
  }
  const int dir = in.pressed_or_repeat(kUp) ? -1 : in.pressed_or_repeat(kDown) ? 1 : 0;
  if (dir) step_inspector(dir);
  InspectorField& field = inspector_fields_[size_t(inspector_sel_)];
  int step = in.pressed_or_repeat(kRight) ? 1 : in.pressed_or_repeat(kLeft) ? -1 : 0;
  if (step && field.adjust) {
    auto adjust = field.adjust;  // may replace the panel
    adjust(step, in.held(kR));
  }
  if (in.pressed(kA) && field.press) {
    auto press = field.press;  // may close or replace the panel
    press();
    invalidate_all();
    return;
  }
  if (in.pressed_or_repeat(kUp | kDown | kLeft | kRight)) invalidate_all();
}

void App::step_inspector(int dir) {
  // Headings are passed over (a panel of nothing but headings would stop after one lap).
  const int n = int(inspector_fields_.size());
  for (int i = 0; i < n; ++i) {
    inspector_sel_ = (inspector_sel_ + dir + n) % n;
    if (!inspector_fields_[size_t(inspector_sel_)].heading) break;
  }
  invalidate_all();
}

// --- Frame ----------------------------------------------------------------------------------

void App::handle_global() {
  const InputTracker& in = input_;
  // A held-button edit is over once neither A nor B is held, whether or not the view saw the
  // release (on its release frame, the view ends it itself, after acting on it).
  if (!in.held(kA) && !in.held(kB) && !in.released(kA) && !in.released(kB)) history_.end_gesture();
  if (in.held(kMenu) && in.pressed(kStart)) {
    quit_ = true;
    return;
  }
  // Select + Start, in whichever order, where the launcher leaves it to the app.
  if (p_.select_start_quits() && in.held(kSelect) && in.held(kStart) && in.pressed(kSelect | kStart)) {
    quit_ = true;
    return;
  }
  // Menu on its own: the settings of what the screen shows (toggle_screen_menu()), but where Menu
  // is for quitting (the quit menu, in frame()).
  if (p_.menu_quits()) menu_used_ = true;
  else if (in.pressed(kMenu)) menu_used_ = false;
  if (in.held(kMenu) && in.pressed(~uint32_t(kMenu))) menu_used_ = true;
  if (in.released(kMenu) && !menu_used_ && !name_edit_) {
    // A list open on the sound page (the sound picker, the file list): Menu closes it, as its X.
    if (view_ == View::Instrument && !inspector_open() && instrument_->cancel_list()) return;
    toggle_screen_menu();  // a second tap puts it away
    return;
  }
  // L2 / R2: the previous / next view, in one press (Select + Left / Right does the same).
  if (!name_edit_ && (in.pressed(kL2) || in.pressed(kR2))) {
    step_view(in.pressed(kR2) ? 1 : -1);
    return;
  }
  if (in.held(kSelect)) {
    // Select's shortcuts (undo, copy, paste, another view) end a held-button edit: what they do
    // is never part of it, and the view won't see that button's release while Select is down.
    if (in.pressed(~uint32_t(kSelect))) history_.end_gesture();
    if (in.pressed(kB)) message(history_.undo() ? "Undone" : "Nothing to undo");
    if (in.pressed(kA)) message(history_.redo() ? "Redone" : "Nothing to redo");
    if (in.pressed(kLeft) || in.pressed(kRight)) step_view(in.pressed(kRight) ? 1 : -1);
    if (view_ == View::PianoRoll && (in.pressed(kUp) || in.pressed(kDown))) roll_->set_lane_focus(in.pressed(kDown));
    // In the sound view, Up / Down choose the track (elsewhere the arrangement is where to pick one).
    if (view_ == View::Instrument && (in.pressed(kUp) || in.pressed(kDown))) set_track(track_ + (in.pressed(kDown) ? 1 : -1));
    // Select + X: what Menu does, the settings of what the screen shows (Menu is awkward to reach
    // on some handhelds, or kept by the system).
    if (in.pressed(kX) && !name_edit_) toggle_screen_menu();
    // Select + Y in the sound and mixer views, or on an effect's row: learn a knob for the setting.
    const bool mix_row = inspector_open() && inspector_fields_[size_t(inspector_sel_)].param != kParamNone;
    if (in.pressed(kY) && (mix_row || view_ == View::Mixer || view_ == View::Instrument)) learn_selected();
    // Copy and paste: Y copies, R pastes at the cursor.
    if (in.pressed(kY) || in.pressed(kR)) {
      if (view_ == View::PianoRoll) in.pressed(kY) ? roll_->copy() : roll_->paste();
      else if (view_ == View::Arrangement) in.pressed(kY) ? arrangement_->copy() : arrangement_->paste();
    }
    return;
  }
  // L or R + Start: play from the cursor. (Select + Start is the handhelds' usual "close the app"
  // shortcut, so it's left alone.)
  if (in.pressed(kStart) && (in.held(kL) || in.held(kR))) {
    play_from(view_ == View::PianoRoll ? roll_->cursor_song_position() : arrangement_->cursor_song_position());
    invalidate(top_bar_);
    return;
  }
  if (in.pressed(kStart)) start_or_stop();
}

void App::start_or_stop() {
  if (engine_->playing()) {
    engine_->stop();
  } else if (!audio_ok_) {
    message(kNoSoundMessage, 4);
  } else {
    // From the arrangement: the whole song. From the roll: the clip being edited.
    const Placement* pl = open_placement();
    play_from(view_ == View::PianoRoll && pl ? pl->start : project_.loop_start);
  }
  invalidate(top_bar_);
}

void App::play_from(Tick position) {
  // The loop follows the view: the edited clip's placement in the roll, the song in the
  // arrangement. Transport settings aren't edits, so they bypass the undo history.
  const Placement* pl = open_placement();
  if (view_ == View::PianoRoll && pl) {
    project_.loop_start = pl->start;
    project_.loop_end = pl->start + pl->length;
  } else {
    project_.loop_start = 0;
    project_.loop_end = std::max(project_.bar_ticks(), project_.round_up_to_bar(project_.song_end()));
  }
  project_.loop = !loop_off_;  // on, unless a controller's Loop button turned it off
  if (position < project_.loop_start || position >= project_.loop_end) position = project_.loop_start;
  ++transport_changes_;
  sync_engine();
  engine_->locate(position);
  engine_->play();
  invalidate(top_bar_);
}

void App::sync_engine() {
  if (history_.revision() == synced_revision_ && transport_changes_ == synced_transport_ && loads_done_ == synced_loads_)
    return;
  synced_revision_ = history_.revision();
  synced_transport_ = transport_changes_;
  synced_loads_ = loads_done_;
  engine_->submit(build_snapshot(project_, p_.max_tracks(), ++snapshot_counter_,
                                 [this](const std::string& path) { return load_sample(path).get(); },
                                 [this](const std::string& path) { return load_multisample(path); }
#if TWILL_PLUGINS
                                 , [this](const Track& t) { return plugin_instance(t); }
#endif
                                 , [this](const std::string& path) { return load_fm_bank(path); }
                                 ));
}

void App::autosave(bool force) {
#if TWILL_PLUGINS
  if (history_.revision() == saved_revision_ && !plugin_dirty_) return;
  if (!force && p_.micros() - last_edit_us_ < kAutosaveDelayUs) return;
  capture_plugin_states();
  if (p_.write_file(kAutosaveName, save_project(project_))) {
    saved_revision_ = history_.revision();
    plugin_dirty_ = false;
  } else {
    p_.log("autosave failed");
  }
#else
  if (history_.revision() == saved_revision_) return;  // (~0 forces a save after a rename)
  if (!force && p_.micros() - last_edit_us_ < kAutosaveDelayUs) return;
  if (p_.write_file(kAutosaveName, save_project(project_))) saved_revision_ = history_.revision();
  else p_.log("autosave failed");
#endif
}

bool App::frame(const InputState& state, Canvas& canvas) {
  const uint64_t now = p_.micros();
  input_.update(state.held, now);
  if (state.quit_requested) quit_ = true;
  // The window moved to a screen with another scaling: everything follows (times the UI size).
  if (p_.ui_scale() != platform_scale_) {
    platform_scale_ = p_.ui_scale();
    scale_ = platform_scale_ * float(ui_size_) / 100;
    size_ = Size{};
  }
  if (canvas.width() != size_.w || canvas.height() != size_.h) layout(canvas);
  // Keyboard or game controller: everything that names a button is drawn again in the other's terms.
  if (p_.keyboard_labels() != keyboard_labels_) {
    keyboard_labels_ = p_.keyboard_labels();
    invalidate_all();
  }
  if (!soundfont_warning_.empty()) {  // after what opening the song said, joined to it
    const std::string said = now < message_until_us_ ? message_ : std::string();
    message(said.empty() ? soundfont_warning_ : said + ". " + soundfont_warning_, 8);
    soundfont_warning_.clear();
  }
  if (quick_start_pending_) {  // after the labels: it names buttons or keys
    quick_start_pending_ = false;
    open_quick_start();
  }
  // Twice a second: the audio load's peak into the last 3 s, and a live panel redrawn to show it.
  if (now - live_redraw_us_ >= 500000) {
    live_redraw_us_ = now;
    load_slot_ = (load_slot_ + 1) % 6;
    load_peaks_[load_slot_] = engine_->take_load_peak();
    if (inspector_open() && inspector_live_) invalidate(inspector_rect_);
  }

  pump_loads();
  poll_sync();
  // While a preset loads: its progress in the hint bar, a few times a second.
  if (!loader_->idle() && now - load_redraw_us_ >= 150000) {
    load_redraw_us_ = now;
    invalidate(hint_bar_);
    if (view_ == View::Instrument) invalidate(content_);
  }
  // Who has the buttons this frame: the quit menu (where Menu is for quitting), a plugin's screen,
  // or the app. The rest of the frame goes on as ever.
  bool app_has_buttons = false;
  if (p_.menu_quits() && input_.pressed(kMenu)) {
    if (quit_menu_) close_quit_menu();
    else open_quit_menu();
  } else if (quit_menu_) {
    handle_quit_menu();
  }
#if TWILL_PLUGINS
  else if (screen_.inst) {
    run_plugin_screen(canvas);
  }
#endif
  else {
    app_has_buttons = true;
  }
  typed_ = state.text;
  erase_back_ = int(std::count(state.commands.begin(), state.commands.end(), Command::EraseBack));
  if (app_has_buttons) {
    handle_global();
    // While Select or Menu is held, buttons belong to the global chords above, not the view.
    if (notice_open()) {
      if (input_.pressed(kA) || input_.pressed(kB) || input_.pressed(kX)) {
        notice_title_.clear();
        notice_text_.clear();
        input_.consume_held();
        invalidate_all();
      }
    } else if (!input_.held(kSelect) && !input_.held(kMenu)) {
      if (name_edit_) handle_name_edit();
      else if (inspector_open()) handle_inspector();
      else if (view_ == View::Arrangement) arrangement_->handle_input();
      else if (view_ == View::PianoRoll) roll_->handle_input();
      else if (view_ == View::Instrument) instrument_->handle_input();
      else mixer_->handle_input();
    }
  }

  // A computer keyboard's shortcuts, after the buttons (Ctrl held: the keys pressed no buttons).
  if (app_has_buttons)
    for (Command c : state.commands) command(c);
  // Files dropped on a computer's window.
  if (app_has_buttons && p_.computer())
    for (const std::string& path : state.dropped) take_dropped(path);
  typed_.clear();
  erase_back_ = 0;
  // Typing a name on a computer: its letters are text, not buttons, while the editor is open.
  p_.set_typing(name_edit_ && app_has_buttons);
  // A list open: on a computer, Enter chooses in it (as A), instead of being Start.
  const bool enter_chooses = app_has_buttons && !name_edit_ &&
                             (quit_menu_ || inspector_open() || (view_ == View::Instrument && instrument_->browsing()));
  p_.set_enter_chooses(enter_chooses);
  // The hints then name Enter for A (and Space for Start).
  if (enter_chooses != enter_labels_) {
    enter_labels_ = enter_chooses;
    if (keyboard_labels_) invalidate_all();
  }

  // The pointer, where there is one: the quit menu's, or the app's (a plugin's screen takes none).
  pointer_.update(state.pointer, now, u(4));
  if (quit_menu_) {
    for (const Gesture& g : pointer_.gestures()) pointer_quit_menu(g);
  } else if (app_has_buttons) {
    handle_pointer();
  }

  if (p_.computer() && !quit_menu_) update_hover(state.pointer, now);

  if (history_.revision() != last_revision_seen_) {
    last_revision_seen_ = history_.revision();
    last_edit_us_ = now;
    validate_open_clips();
    invalidate_all();
  }
  handle_midi();
  // Playing music, or played on a MIDI keyboard in the last five minutes: no dimming or sleeping.
  const bool awake = engine_->playing() || (last_midi_in_us_ && p_.micros() - last_midi_in_us_ < 300000000ull);
  if (awake != awake_) {
    awake_ = awake;
    p_.keep_awake(awake);
  }
  sync_engine();
  engine_->collect_garbage();
  free_unused_samples();
#if TWILL_PLUGINS
  tend_plugins();
#endif
  autosave(false);
#if TWILL_PLUGINS
  if (screen_.inst) {  // drawn by run_plugin_screen, and the quit menu over it
    if (quit_menu_) draw_quit_menu(canvas);
    screenshot_if_asked(canvas);
    return !quit_;
  }
#endif

  if (view_ == View::Arrangement) arrangement_->tick();
  else if (view_ == View::PianoRoll) roll_->tick();
  else if (view_ == View::Instrument) instrument_->tick();
  else mixer_->tick();
  if (!message_.empty() && now > message_until_us_) {
    message_.clear();
    invalidate(hint_bar_);
  }
  if (input_.pressed(~0u) || input_.released(~0u)) invalidate(hint_bar_);  // hints follow held buttons
  if (engine_->playing()) invalidate(top_bar_);  // the position readout
  poll_battery(now);
  // Out of voices: say so for a moment, rather than notes just dropping out.
  const uint32_t stolen = engine_->voices_stolen();
  if (stolen != voices_stolen_seen_) {
    voices_stolen_seen_ = stolen;
    voices_full_until_us_ = now + 1500000;
    invalidate(top_bar_);
  } else if (voices_full_until_us_ && now > voices_full_until_us_) {
    voices_full_until_us_ = 0;
    invalidate(top_bar_);
  }

  draw(canvas);
  if (quit_menu_) draw_quit_menu(canvas);
  screenshot_if_asked(canvas);
  return !quit_;
}

// --- The quit menu (Platform::menu_quits) -------------------------------------------------------

std::vector<std::string> App::quit_menu_items() const {
  std::vector<std::string> v;
  for (const QuitItem& i : quit_items_) v.push_back(i.label);
  return v;
}

void App::open_quit_menu() {
  quit_items_.clear();
#if TWILL_PLUGINS
  if (screen_.inst) {
    bool quit = false;  // its buttons let go of while the menu has them
    screen_.inst->screen_frame(0, screen_.pixels.data(), screen_.w, quit);
  }
#endif
  // The cursor starts on the first, the harmless one, so a stray A never quits: Back to Twill
  // closes the menu, or over a plugin's screen leaves it for the Sound page, as the launcher's
  // Close does.
  quit_items_.push_back({"Back to Twill", QuitItem::Back});
  quit_items_.push_back({"Sleep", QuitItem::Sleep});
  quit_items_.push_back({"Quit Twill", QuitItem::Quit});
  quit_sel_ = 0;
  quit_menu_ = true;
}

void App::close_quit_menu() {
  if (!quit_menu_) return;
  quit_menu_ = false;
  input_.consume_all();  // the button that closed it does nothing more when let go of
  menu_used_ = true;
#if TWILL_PLUGINS
  if (screen_.inst) {
    screen_.cleared = false;  // its frame again, whole
    screen_.ignored = input_.raw();
    return;
  }
#endif
  invalidate_all();
}

void App::handle_quit_menu() {
  const InputTracker& in = input_;
  const int n = int(quit_items_.size());
  if (in.pressed(kB)) return close_quit_menu();
  if (in.pressed_or_repeat(kUp)) quit_sel_ = (quit_sel_ + n - 1) % n;
  if (in.pressed_or_repeat(kDown)) quit_sel_ = (quit_sel_ + 1) % n;
  if (in.pressed(kA)) do_quit_item();
}

void App::do_quit_item() {
  const QuitItem::Action what = quit_items_[size_t(quit_sel_)].action;
  close_quit_menu();
  if (what == QuitItem::Back) {
#if TWILL_PLUGINS
    close_plugin_screen();
#endif
  } else if (what == QuitItem::Quit) {
    quit_ = true;
  } else {
    // Saved first, in case the battery runs out while it sleeps; the song stops.
    if (engine_->playing()) engine_->stop();
    autosave(true);
    std::string why;
    if (!p_.sleep(why)) message(why.empty() ? std::string("It wouldn't sleep") : why);
    invalidate_all();
  }
}

Rect App::quit_menu_rect() const {
  const int row_h = int(u(kPanelRowH + 4));
  const int w = std::min(size_.w - int(u(32)), int(u(260)));
  const int h = int(u(44)) + int(quit_items_.size()) * row_h + int(u(30));
  return Rect{(size_.w - w) / 2, (size_.h - h) / 2, w, h};
}

Rect App::quit_item_rect(int item) const {
  if (!quit_menu_ || item < 0 || item >= int(quit_items_.size())) return Rect{};
  const Rect r = quit_menu_rect();
  const int row_h = int(u(kPanelRowH + 4));
  return Rect{r.x + int(u(8)), r.y + int(u(42)) + item * row_h, r.w - int(u(16)), row_h};
}

void App::draw_quit_menu(Canvas& c) {
  // A card in the middle of the display: the app's name, a rule, the items, the selected one an ink
  // block, and the keys.
  const Font& tf = Font::get(FontFace::CondensedBold, u(kPanelTitle));
  const Font& f = Font::get(FontFace::CondensedSemiBold, u(kPanelText + 2));
  const Font& kf = Font::get(FontFace::CondensedSemiBold, u(kPanelText - 1));
  const int pad = int(u(16)), row_h = int(u(kPanelRowH + 4));
  const Rect r = quit_menu_rect();
  c.reset_clip();
  c.fill(Rect{r.x + int(u(4)), r.y + int(u(4)), r.w, r.h}, Color::rgb(0).with_alpha(60));
  c.fill(r, theme_.panel);
  c.stroke_rect(r, std::max(1, int(u(1))), theme_.text);
  c.text(tf, r.x + pad, r.y + int(u(26)), "TWILL STUDIO", theme_.text, u(kCapsSpacing));
  c.fill(Rect{r.x + pad, r.y + int(u(34)), r.w - 2 * pad, std::max(1, int(u(1)))}, theme_.text);
  int y = r.y + int(u(42));
  for (size_t i = 0; i < quit_items_.size(); ++i) {
    const bool sel = int(i) == quit_sel_;
    if (sel) c.fill(Rect{r.x + int(u(8)), y + 1, r.w - int(u(16)), row_h - 2}, theme_.chip_active);
    c.text(f, r.x + pad, f.baseline_in(y, row_h), quit_items_[i].label.c_str(), sel ? theme_.chip_active_text : theme_.text);
    y += row_h;
  }
  c.text(kf, r.x + pad, r.bottom() - int(u(10)), "A: DO    B OR MENU: CLOSE", theme_.text_secondary, u(kCapsSpacing));
}

std::vector<uint8_t> App::encode_bmp(const Canvas& c) {
  const int w = c.width(), h = c.height();
  const uint32_t row = uint32_t(w * 3 + 3) & ~3u, size = 54 + row * uint32_t(h);
  std::vector<uint8_t> out(size, 0);
  auto put = [&out](size_t at, uint32_t v, int bytes) {
    for (int i = 0; i < bytes; ++i) out[at + size_t(i)] = uint8_t(v >> (8 * i));
  };
  out[0] = 'B';
  out[1] = 'M';
  put(2, size, 4);
  put(10, 54, 4);  // where the pixels start
  put(14, 40, 4);  // BITMAPINFOHEADER
  put(18, uint32_t(w), 4);
  put(22, uint32_t(h), 4);  // bottom row first
  put(26, 1, 2);
  put(28, 24, 2);
  put(34, row * uint32_t(h), 4);
  for (int y = 0; y < h; ++y) {
    const uint32_t* src = c.pixels() + size_t(h - 1 - y) * size_t(c.stride());
    uint8_t* dst = &out[54 + size_t(y) * row];
    for (int x = 0; x < w; ++x) {
      dst[3 * x] = uint8_t(src[x]);
      dst[3 * x + 1] = uint8_t(src[x] >> 8);
      dst[3 * x + 2] = uint8_t(src[x] >> 16);
    }
  }
  return out;
}

void App::screenshot_if_asked(const Canvas& c) {
  const uint64_t now = p_.micros();
  if (now - screenshot_checked_us_ < 500000) return;
  screenshot_checked_us_ = now;
  std::vector<uint8_t> request;
  if (!p_.read_file(kScreenshotRequest, request)) return;
  p_.remove_file(kScreenshotRequest);
  p_.make_dir("screenshots");
  std::vector<Platform::DirEntry> taken;
  p_.list_dir("screenshots", taken);
  std::string name;
  for (int n = 1; name.empty(); ++n) {
    const std::string candidate = "screen-" + std::to_string(n) + ".bmp";
    bool used = false;
    for (const Platform::DirEntry& e : taken) used = used || e.name == candidate;
    if (!used) name = candidate;
  }
  if (p_.write_file(("screenshots/" + name).c_str(), encode_bmp(c))) p_.log("screenshot: screenshots/%s", name.c_str());
  else p_.log("screenshot: couldn't write screenshots/%s", name.c_str());
}

// --- Drawing --------------------------------------------------------------------------------

void App::invalidate(const Rect& r) {
  if (!r.empty()) dirty_.push_back(r);
}

void App::invalidate_all() { invalidate(Rect{0, 0, size_.w, size_.h}); }

void App::layout(const Canvas& c) {
  size_ = Size{c.width(), c.height()};
  int top = int(u(kTopBarH)), hints = int(u(kHintBarH));
  top_bar_ = Rect{0, 0, size_.w, top};
  hint_bar_ = Rect{0, size_.h - hints, size_.w, hints};
  content_ = Rect{0, top, size_.w, size_.h - top - hints};
  int iw = int(u(kPanelW));
  inspector_rect_ = Rect{content_.right() - iw, content_.y, iw, content_.h};
  invalidate_all();
}

void App::draw(Canvas& c) {
  if (dirty_.empty()) return;
  // Merge into a few rectangles, then draw each in horizontal strips: a strip stays in the CPU
  // cache while every layer is drawn over it (design §7, measured in M0).
  Rect all;
  for (const Rect& r : dirty_) all = all.unite(r);
  std::vector<Rect> regions = dirty_.size() > 8 ? std::vector<Rect>{all} : dirty_;
  dirty_.clear();
  for (const Rect& region : regions) {
    for (int y = region.y - region.y % kStrip; y < region.bottom(); y += kStrip) {
      Rect strip = Rect{0, y, size_.w, kStrip}.intersect(region);
      if (strip.empty()) continue;
      c.set_clip(strip);
      if (!strip.intersect(top_bar_).empty()) draw_top_bar(c);
      if (!strip.intersect(content_).empty()) {
        if (view_ == View::Arrangement) arrangement_->draw(c);
        else if (view_ == View::PianoRoll) roll_->draw(c);
        else if (view_ == View::Instrument) instrument_->draw(c);
        else mixer_->draw(c);
        if (inspector_open()) draw_inspector(c);
        if (name_edit_) draw_name_edit(c);
        if (notice_open()) draw_notice(c);
        if (tooltip_shown()) draw_tooltip(c);
      }
      if (!strip.intersect(hint_bar_).empty()) draw_hint_bar(c);
    }
  }
  c.reset_clip();
}

namespace {
using View = App::View;
constexpr View kTabViews[] = {View::Arrangement, View::PianoRoll, View::Instrument, View::Mixer};
const char* tab_name(View v) {
  return v == View::Arrangement ? "ARRANGE" : v == View::PianoRoll ? "ROLL" : v == View::Instrument ? "SOUND" : "MIX";
}

// A lightning bolt filling `w` x `h` pixels from (x, y), antialiased: the fonts are ASCII only.
void draw_bolt(Canvas& c, int x, int y, int w, int h, Color colour) {
  constexpr float px[] = {0.45f, 0.00f, 0.40f, 0.20f, 1.00f, 0.60f, 0.90f};
  constexpr float py[] = {0.00f, 0.58f, 0.58f, 1.00f, 0.40f, 0.40f, 0.00f};
  constexpr int n = 7, s = 4;  // s x s samples a pixel
  for (int j = 0; j < h; ++j)
    for (int i = 0; i < w; ++i) {
      int hits = 0;
      for (int sy = 0; sy < s; ++sy)
        for (int sx = 0; sx < s; ++sx) {
          const float u = (i + (sx + 0.5f) / s) / w, v = (j + (sy + 0.5f) / s) / h;
          bool in = false;
          for (int k = 0, m = n - 1; k < n; m = k++)
            if ((py[k] > v) != (py[m] > v) && u < (px[m] - px[k]) * (v - py[k]) / (py[m] - py[k]) + px[k]) in = !in;
          hits += in;
        }
      if (hits) c.fill(Rect{x + i, y + j, 1, 1}, colour.with_alpha(uint8_t(hits * 255 / (s * s))));
    }
}
}  // namespace

void App::draw_top_bar(Canvas& c) {
  const Rect& r = top_bar_;
  c.fill(r, theme_.header);
  c.fill(Rect{r.x, r.bottom() - std::max(1, int(u(1))), r.w, std::max(1, int(u(1)))}, theme_.text);
  const Font& fb = Font::get(FontFace::CondensedBold, u(kTopText));
  const Font& fs = Font::get(FontFace::CondensedSemiBold, u(kTopText - 2));
  const int base = fb.baseline_in(r.y, r.h - int(u(1)));
  const int mid = base - fb.cap_height() / 2;

  // Right side first, so the left side knows how much room it has: the transport. A triangle when
  // playing, a square when stopped; while notes are cut off for want of voices, "VOICES FULL".
  char pos_text[16], tempo_text[32];
  const Tick pos = engine_->position();
  const Tick bar = project_.bar_ticks();
  std::snprintf(pos_text, sizeof pos_text, "%d.%d", pos / bar + 1, pos % bar / project_.beat_ticks() + 1);
  if (tempo_override_ > 0)  // following a MIDI clock: the master's tempo
    std::snprintf(tempo_text, sizeof tempo_text, "EXT %.1f BPM", clock_in_.bpm());
  else
    std::snprintf(tempo_text, sizeof tempo_text, "%.0f BPM", project_.tempo);
  const bool full = voices_full_until_us_ != 0;
  const float gap = u(12), icon = u(10);
  float x_right = r.right() - u(10) - fb.measure(tempo_text);
  c.text(fb, x_right, base, tempo_text, theme_.text);
  x_right -= gap + fb.measure(pos_text);
  c.text(fb, x_right, base, pos_text, theme_.text);
  if (full) {
    x_right -= u(8) + fb.measure("VOICES FULL");
    c.text(fb, x_right, base, "VOICES FULL", theme_.warning);
  } else {
    x_right -= u(7) + icon;
    const int ix = int(x_right), half = int(icon / 2);
    if (engine_->playing()) {  // a triangle pointing right
      for (int i = 0; i <= half; ++i) c.fill(Rect{ix, mid - half + i, int(icon * i / half * 0.8f) + 1, 1}, theme_.text);
      for (int i = 0; i < half; ++i) c.fill(Rect{ix, mid + half - i, int(icon * i / half * 0.8f) + 1, 1}, theme_.text);
    } else {
      c.fill(Rect{ix + int(u(1)), mid - half + int(u(1)), int(icon - u(2)), int(icon - u(2))}, theme_.text_secondary);
    }
  }
  // The transport, for the pointer: from the triangle (or VOICES FULL) to the tempo.
  transport_rect_ = Rect{int(x_right - u(4)), r.y, r.right() - int(x_right - u(4)), r.h};
  // The battery, if the user asked for it: just left of the transport. It gives way to the tabs on
  // a narrow screen (and the track name gives way to it), and to REC while recording, which matters
  // more then and would otherwise leave no room for the track name at 640 x 480. It stands closer
  // to its neighbours than the rest of the bar, which on a 640 x 480 screen leaves a short track
  // name whole.
  float name_gap = gap;  // between the track name and what's right of it
  const std::string battery = recording_ || sampling_ ? std::string() : battery_text();
  if (!battery.empty()) {
    float tabs_end = r.x + u(6);
    for (View v : kTabViews) tabs_end += fb.measure(tab_name(v)) + u(16);
    // The L2 and R2 keycaps either side of the tabs.
    const Font& kf = Font::get(FontFace::CondensedBold, u(kHintText));
    for (const char* button : {"L2", "R2"}) tabs_end += keycap_width(kf, caps(key_name(button)).c_str(), u(1)) + u(4);
    // While charging, a bolt just before the figure.
    const int bolt_h = fb.cap_height(), bolt_w = int(bolt_h * 0.65f + 0.5f);
    const float bolt = battery_.charging ? bolt_w + u(2) : 0;
    const float w = bolt + fb.measure(battery.c_str());
    const float beside = u(8);
    if (x_right - beside - w > tabs_end + gap) {
      x_right -= beside + w;
      name_gap = beside;
      const bool low = !battery_.charging && battery_.percent <= kBatteryLow;
      // Quiet grey as a rule; the ink (with its bolt) while charging; orange when it's nearly flat.
      const Color ink = low ? theme_.warning : battery_.charging ? theme_.text : theme_.text_secondary;
      if (battery_.charging) draw_bolt(c, int(x_right), base - bolt_h, bolt_w, bolt_h, ink);
      c.text(fb, x_right + bolt, base, battery.c_str(), ink);
    }
  }
  if (sustain_ && !recording_ && !sampling_) {  // a keyboard's sustain pedal is down
    x_right -= gap + fb.measure("PEDAL");
    name_gap = gap;
    c.text(fb, x_right, base, "PEDAL", theme_.text_secondary);
  }
  if (recording_ || sampling_) {
    x_right -= gap + fb.measure("REC");
    name_gap = gap;
    c.text(fb, x_right, base, "REC", theme_.cursor);
    const int d = int(u(8));
    x_right -= u(4) + d;
    c.fill_rounded(Rect{int(x_right), mid - d / 2, d, d}, d / 2.0f, theme_.cursor);
  }

  // View tabs: the current one an ink block, between the buttons that step through them (L2 and
  // R2, keys 1 and 2), so the way to the other views is on screen.
  float x = r.x + u(6);
  const Font& kf = Font::get(FontFace::CondensedBold, u(kHintText));
  const int cap_h = r.h - int(u(14)), cap_y = mid - cap_h / 2;
  auto view_key = [&](const char* button) {
    const std::string k = caps(key_name(button));
    x += draw_keycap(c, kf, int(x), cap_y, cap_h, k.c_str(), theme_.text_secondary, theme_.header, false, u(1)) + u(3);
  };
  view_key("L2");
  for (View v : kTabViews) {
    const char* name = tab_name(v);
    const float w = fb.measure(name) + u(14);
    tab_rects_[int(v)] = Rect{int(x), r.y, int(w + u(2)), r.h};
    if (v == view_) {
      c.fill(Rect{int(x), r.y + int(u(5)), int(w), r.h - int(u(10))}, theme_.chip_active);
      c.text(fb, x + u(7), base, name, theme_.chip_active_text);
    } else {
      c.text(fb, x + u(7), base, name, theme_.text_secondary);
    }
    x += w + u(2);
  }
  x += u(1);
  view_key("R2");

  // Current track: colour swatch, name, and engine if there's room.
  x += u(12);
  if (!project_.tracks.empty()) {
    const Track& t = project_.tracks[size_t(track_)];
    const int d = int(u(10));
    // The name, shortened if it would run into the transport; with no room for a few letters
    // (a square screen), no swatch or name at all.
    std::string name = caps(t.name);
    const float room = x_right - name_gap - (x + d + u(6));
    if (room < fb.measure("KIC")) return;
    c.fill(Rect{int(x), mid - d / 2, d, d}, track_colour(track_));
    while (name.size() > 1 && fb.measure(name.c_str()) > room) name.pop_back();
    x = c.text(fb, x + d + u(6), base, name.c_str(), theme_.text);
    const std::string engine = caps(sound_summary(t));
    const float sp = u(kCapsSpacing);
    if (x + u(8) + fs.measure(engine.c_str(), sp) < x_right - name_gap)
      c.text(fs, x + u(8), base, engine.c_str(), theme_.text_secondary, sp);
  }
}

std::string App::key_name(const std::string& buttons) const {
  if (!keyboard_labels_) return buttons;
  // In a list Enter is A, and Start is Space alone (Sdl2Platform::set_enter_chooses).
  static const struct { const char* button; const char* key; } kInList[] = {{"a", "Enter"}, {"start", "Space"}};
  // As Sdl2Platform maps the keyboard; "Sel" and "L"/"R" are the hints' short forms.
  static const struct { const char* button; const char* key; } kNames[] = {
      {"a", "X"},  {"b", "Z"},  {"x", "S"},  {"y", "A"},  {"l", "Q"},          {"r", "W"},        {"l1", "Q"},
      {"r1", "W"}, {"l2", "1"}, {"r2", "2"}, {"start", "Enter"}, {"select", "Tab"}, {"sel", "Tab"}, {"menu", "Esc"},
      {"d-pad", "Arrows"}};
  std::string out, word;
  auto flush = [&] {
    std::string lower;
    for (char ch : word) lower += char(std::tolower(static_cast<unsigned char>(ch)));
    bool named = false;
    if (enter_labels_)
      for (const auto& n : kInList)
        if (lower == n.button) {
          word = n.key;
          named = true;
          break;
        }
    for (const auto& n : kNames)
      if (!named && lower == n.button) {
        word = n.key;
        break;
      }
    out += word;
    word.clear();
  };
  for (char ch : buttons) {
    if (ch == '+' || ch == '/' || ch == ' ' || ch == ':' || ch == ',') {
      flush();
      out += ch;
    } else {
      word += ch;
    }
  }
  flush();
  return out;
}

void App::draw_hint_bar(Canvas& c) {
  const Rect& r = hint_bar_;
  c.fill(r, theme_.hint_bar);
  const Font& fb = Font::get(FontFace::CondensedBold, u(kHintText));
  const Font& fs = Font::get(FontFace::CondensedSemiBold, u(kHintText));
  const int base = fs.baseline_in(r.y, r.h);
  const float sp = u(0.4f);

  std::vector<Hint> hints;
  if (notice_open()) {
    hints = {{"A", "OK"}};
  } else if (input_.held(kSelect)) {
    // Most important first: the bar drops what doesn't fit (a 640-pixel screen shows about four).
    hints = {{"Left/Right", "view"}, {"X", "settings"}, {"B", "undo"}, {"A", "redo"}};
    if (view_ == View::Instrument) hints.push_back({"Up/Down", "track"});
    if (view_ == View::PianoRoll || view_ == View::Arrangement) {
      hints.push_back({"Y", "copy"});
      hints.push_back({"R", "paste"});
    }
    if (view_ == View::PianoRoll) hints.push_back({"Up/Down", "notes/lane"});
  } else if (input_.held(kMenu)) {
    hints = {{"release", "settings: theme, tempo, save..."}, {"Start", "quit"}};
  } else if (inspector_open()) {
    // Only what this panel's rows can do: a read-only page (Controls, About) just scrolls.
    bool adjusts = false, presses = false;
    for (const InspectorField& field : inspector_fields_) adjusts |= bool(field.adjust), presses |= bool(field.press);
    hints = {{"Up/Down", adjusts || presses ? "choose" : "scroll"}};
    if (adjusts) hints.push_back({"Left/Right", "change"});
    if (presses) hints.push_back({"A", "do"});
    if (adjusts) hints.push_back({"R+", "bigger steps"});
    hints.push_back({"X/B", "close"});
  } else {
    hints = view_ == View::Arrangement ? arrangement_->hints()
            : view_ == View::PianoRoll ? roll_->hints()
            : view_ == View::Instrument ? instrument_->hints()
                                        : mixer_->hints();
    // With no button held, say where the settings are, second so that small screens show it too:
    // the panel is where to find everything else.
    // Not over a list on the sound page: its own keys need the room.
    if (!input_.any_held() && !(view_ == View::Instrument && instrument_->browsing()))
      hints.insert(hints.begin() + std::min<size_t>(1, hints.size()), {"Sel+X", "settings"});
  }
  // A message takes the right end; hints fill from the left, most important first, and stop
  // before they would run into it or off the screen. Each hint is its buttons as a keycap, then
  // what they do.
  float limit = r.right() - u(8);
  std::string loading_name;
  int done = 0, total = 0;
  std::string shown = message_;
  if (shown.empty() && loading_status(loading_name, done, total))
    shown = "Loading " + loading_name + (total ? ": " + std::to_string(done) + " of " + std::to_string(total) : std::string("..."));
  if (!shown.empty()) {
    const std::string m = caps(shown);
    const float w = fs.measure(m.c_str(), sp);
    c.text(fs, limit - w, base, m.c_str(), theme_.cursor.mix(theme_.hint_text, 60), sp);
    limit -= w + u(16);
  }
  float x = r.x + u(7);
  const int cap_y = r.y + int(u(5)), cap_h = r.h - int(u(10));
  for (const Hint& h : hints) {
    const std::string keys = caps(key_name(h.keys)), action = caps(h.action);
    const int kw = keycap_width(fb, keys.c_str(), u(1));
    const float w = kw + u(5) + fs.measure(action.c_str(), sp);
    if (x + w > limit) break;
    draw_keycap(c, fb, int(x), cap_y, cap_h, keys.c_str(), theme_.keycap, theme_.keycap_text, false, u(1));
    x = c.text(fs, x + kw + u(5), base, action.c_str(), theme_.hint_text, sp) + u(11);
  }
}

int App::draw_panel_frame(Canvas& c, const char* title) {
  // A sheet a shade lighter than the page, casting a soft shadow to the left.
  const Rect& r = inspector_rect_;
  draw_shadow(c, r.x, r.y, r.h, int(u(8)), true, theme_.shadow_strength);
  c.fill(r, theme_.panel);
  c.vline(r.x, r.y, r.bottom(), theme_.grid_bar);
  const Font& tf = Font::get(FontFace::CondensedBold, u(kPanelTitle));
  c.text(tf, r.x + u(12), r.y + int(u(24)), title, theme_.text);
  const int rule_y = r.y + int(u(32));
  c.fill(Rect{r.x + int(u(8)), rule_y, r.w - int(u(16)), std::max(1, int(u(1)))}, theme_.text);
  return rule_y + int(u(4));
}

std::string App::with_keys(const std::string& help) const {
  std::string text;
  for (size_t i = 0; i < help.size(); ++i) {
    const size_t close = help[i] == '{' ? help.find('}', i) : std::string::npos;
    if (close == std::string::npos) {
      text += help[i];
      continue;
    }
    text += key_name(help.substr(i + 1, close - i - 1));
    i = close;
  }
  return text;
}

std::vector<std::string> App::tooltip_at(int x, int y) {
  if (!content_.contains(x, y) || inspector_open() || notice_open() || name_edit_) return {};
  if (view_ == View::Mixer) return mixer_->tooltip_at(x, y);
  if (view_ == View::Instrument) return instrument_->tooltip_at(x, y);
  return {};
}

void App::hide_tooltip() {
  if (tooltip_lines_.empty()) return;
  tooltip_lines_.clear();
  invalidate(tooltip_rect_);
}

void App::update_hover(const std::vector<PointerEvent>& events, uint64_t now) {
  for (const PointerEvent& e : events) {
    if (e.source != PointerEvent::Mouse) continue;
    if (e.type == PointerEvent::Down) mouse_down_ = true;
    if (e.type == PointerEvent::Up || e.type == PointerEvent::Cancel) mouse_down_ = false;
    if (e.type == PointerEvent::Move && e.x == hover_x_ && e.y == hover_y_) continue;
    if (e.type == PointerEvent::Move || e.type == PointerEvent::Wheel) hover_x_ = e.x, hover_y_ = e.y;
    hover_us_ = now;
    tooltip_tried_ = false;
    hide_tooltip();
  }
  // The pointer's shape: up-and-down arrows on a track header's edge, which drags the tracks' height.
  const bool edge = view_ == View::Arrangement && !inspector_open() && !notice_open() &&
                    (arrangement_->sizing_rows() || (!mouse_down_ && arrangement_->edge_at(hover_x_, hover_y_) >= 0));
  p_.set_cursor(edge ? Platform::Cursor::ResizeUpDown : Platform::Cursor::Arrow);
  if (tooltip_tried_ || mouse_down_ || hover_x_ < 0 || now - hover_us_ < kTooltipUs) return;
  tooltip_tried_ = true;  // once each time the mouse comes to rest
  const std::vector<std::string> parts = tooltip_at(hover_x_, hover_y_);
  if (parts.empty()) return;
  // The title, then the rest wrapped to the box.
  const Font& f = Font::get(FontFace::Regular, u(13));
  const Font& tf = Font::get(FontFace::SemiBold, u(13));
  const int pad = int(u(8)), max_w = int(u(280));
  std::vector<std::string> lines{parts[0]};
  for (size_t i = 1; i < parts.size(); ++i) {
    std::string line, word;
    auto place = [&] {
      if (word.empty()) return;
      const std::string with = line.empty() ? word : line + " " + word;
      if (!line.empty() && f.measure(with.c_str()) > max_w - 2 * pad) {
        lines.push_back(line);
        line = word;
      } else {
        line = with;
      }
      word.clear();
    };
    for (char ch : parts[i]) {
      if (ch == ' ') place();
      else word += ch;
    }
    place();
    if (!line.empty()) lines.push_back(line);
  }
  float w = tf.measure(lines[0].c_str());
  for (size_t i = 1; i < lines.size(); ++i) w = std::max(w, f.measure(lines[i].c_str()));
  const int line_h = int(u(18));
  const int bw = std::min(content_.w, int(w) + 2 * pad), bh = int(lines.size()) * line_h + pad;
  // Below and to the right of the pointer, kept inside the view.
  int bx = hover_x_ + int(u(12)), by = hover_y_ + int(u(18));
  if (bx + bw > content_.right()) bx = std::max(content_.x, content_.right() - bw);
  if (by + bh > content_.bottom()) by = std::max(content_.y, hover_y_ - int(u(8)) - bh);
  tooltip_lines_ = lines;
  tooltip_rect_ = Rect{bx, by, bw + int(u(3)), bh + int(u(3))};  // with its shadow
  invalidate(tooltip_rect_);
}

void App::draw_tooltip(Canvas& c) {
  const Font& f = Font::get(FontFace::Regular, u(13));
  const Font& tf = Font::get(FontFace::SemiBold, u(13));
  const int pad = int(u(8)), line_h = int(u(18)), sh = int(u(3));
  const Rect r{tooltip_rect_.x, tooltip_rect_.y, tooltip_rect_.w - sh, tooltip_rect_.h - sh};
  c.fill(Rect{r.x + sh, r.y + sh, r.w, r.h}, theme_.text.with_alpha(40));
  c.fill(r, theme_.panel);
  c.stroke_rect(r, std::max(1, int(u(1))), theme_.text);
  int y = r.y + pad / 2 + int(u(14));
  for (size_t i = 0; i < tooltip_lines_.size(); ++i) {
    c.text(i ? f : tf, r.x + pad, y, tooltip_lines_[i].c_str(), i ? theme_.text_secondary : theme_.text);
    y += line_h;
  }
}

void App::draw_notice(Canvas& c) {
  // A card in the middle of the view: the title, a rule, the text wrapped to fit, and the key.
  const Font& tf = Font::get(FontFace::CondensedBold, u(kPanelTitle));
  const Font& f = Font::get(FontFace::Regular, u(kPanelText));
  const int w = std::min(content_.w - int(u(40)), int(u(420)));
  const int pad = int(u(16)), line_h = int(u(kPanelText + 6));
  std::vector<std::string> lines;
  std::string line, word;
  auto flush_word = [&] {
    if (word.empty()) return;
    const std::string tried = line.empty() ? word : line + " " + word;
    if (!line.empty() && f.measure(tried.c_str()) > w - 2 * pad) {
      lines.push_back(line);
      line = word;
    } else {
      line = tried;
    }
    word.clear();
  };
  for (char ch : notice_text_) {
    if (ch == ' ') flush_word();
    else word += ch;
  }
  flush_word();
  if (!line.empty()) lines.push_back(line);
  const int h = int(u(44)) + int(lines.size()) * line_h + pad;
  const Rect r{content_.x + (content_.w - w) / 2, content_.y + std::max(int(u(8)), (content_.h - h) / 2), w, h};
  c.fill(Rect{r.x + int(u(4)), r.y + int(u(4)), r.w, r.h}, theme_.text.with_alpha(40));
  c.fill(r, theme_.panel);
  c.stroke_rect(r, std::max(1, int(u(1))), theme_.text);
  const std::string title = caps(notice_title_);
  c.text(tf, r.x + pad, r.y + int(u(26)), title.c_str(), theme_.text);
  c.fill(Rect{r.x + pad, r.y + int(u(34)), r.w - 2 * pad, std::max(1, int(u(1)))}, theme_.text);
  int y = r.y + int(u(44)) + int(u(kPanelText));
  for (const std::string& l : lines) {
    c.text(f, r.x + pad, y, l.c_str(), theme_.text);
    y += line_h;
  }
}

void App::draw_inspector(Canvas& c) {
  const Rect& r = inspector_rect_;
  const std::string title_caps = caps(inspector_title_);
  int y = draw_panel_frame(c, title_caps.c_str());
  if (!inspector_note_.empty()) {  // just after the title, small and quiet (the right end has the scroll arrows)
    const Font& tf = Font::get(FontFace::CondensedBold, u(kPanelTitle));
    const Font& nf = Font::get(FontFace::CondensedSemiBold, u(kPanelText - 2));
    c.text(nf, r.x + u(12) + tf.measure(title_caps.c_str()) + u(10), r.y + int(u(24)), inspector_note_.c_str(),
           theme_.text_secondary);
  }
  const Font& label_f = Font::get(FontFace::CondensedSemiBold, u(kPanelText));
  const Font& value_f = Font::get(FontFace::CondensedBold, u(kPanelText + 2));
  const Font& action_f = Font::get(FontFace::CondensedSemiBold, u(kPanelText + 1));
  const Font& key_f = Font::get(FontFace::CondensedBold, u(kPanelText - 1));
  const float sp = u(kCapsSpacing);
  const int row_h = int(u(kPanelRowH));

  // Rows that don't fit scroll, keeping the selection in view. The last row shown may be cut off
  // at the bottom, which hints at more; arrows beside the title say which way there's more.
  const int n = int(inspector_fields_.size());
  const Rect list{r.x, y, r.w, r.bottom() - int(u(4)) - y};
  inspector_list_ = list;
  inspector_row_h_ = std::max(1, row_h);
  const int visible = std::max(1, list.h / row_h);
  // A heading just above the selection comes into view with it.
  int top = inspector_sel_;
  if (top > 0 && inspector_fields_[size_t(top - 1)].heading) --top;
  if (top < inspector_scroll_) inspector_scroll_ = top;
  if (inspector_sel_ >= inspector_scroll_ + visible) inspector_scroll_ = inspector_sel_ - visible + 1;
  inspector_scroll_ = std::max(0, std::min(inspector_scroll_, n - visible));
  const bool more_above = inspector_scroll_ > 0, more_below = inspector_scroll_ + visible < n;
  const int ah = int(u(5));  // arrow height
  auto arrow = [&](int cx, int tip_y, bool up) {
    for (int i = 0; i < ah; ++i) {
      const int row = up ? tip_y + i : tip_y - i;
      c.fill(Rect{cx - i, row, 2 * i + 1, 1}, theme_.text_secondary);
    }
  };
  const int ax = r.right() - int(u(18)), amid = r.y + int(u(17));
  if (more_above) arrow(ax, amid - ah - int(u(1)), true);
  if (more_below) arrow(ax, amid + ah + int(u(1)), false);

  const Rect saved = c.clip();
  c.set_clip(saved.intersect(list));
  for (int i = inspector_scroll_; i < n && y < list.bottom(); ++i) {
    const InspectorField& field = inspector_fields_[size_t(i)];
    const bool sel = i == inspector_sel_;
    if (field.heading) {
      // A section title: bold spaced capitals with a rule running on to the right.
      const int base = value_f.baseline_in(y, row_h) + int(u(2));
      const float end = c.text(key_f, r.x + u(12), base, field.label.c_str(), theme_.text, u(1));
      c.fill(Rect{int(end + u(8)), base - key_f.cap_height() / 2, int(r.right() - u(12) - end - u(8)),
                  std::max(1, int(u(1)))}, theme_.text);
      y += row_h;
      continue;
    }
    if (sel) c.fill(Rect{r.x + int(u(4)), y + 1, r.w - int(u(8)), row_h - 2}, theme_.chip_active);
    const Color ink = sel ? theme_.chip_active_text : theme_.text;
    const Color quiet = sel ? theme_.chip_active_text : theme_.text_secondary;
    const int base = label_f.baseline_in(y, row_h);
    std::string v = field.value();
    if (field.buttons) {
      // "Sel + X, or Menu": each button a keycap, joined by "+" and "or".
      std::string label = field.label;
      for (size_t at; (at = label.find(", or ")) != std::string::npos;) label.replace(at, 5, " or ");
      float x = r.x + u(12);
      const int cap_y = y + int(u(4)), cap_h = row_h - int(u(8));
      size_t start = 0;
      bool first = true;
      while (start <= label.size()) {
        size_t plus = label.find(" + ", start);
        const std::string part = label.substr(start, plus == std::string::npos ? std::string::npos : plus - start);
        if (!first) x = c.text(key_f, x + u(3), base, "+", quiet) + u(3);
        first = false;
        size_t s2 = 0;
        bool first_alt = true;
        while (s2 <= part.size()) {
          size_t orr = part.find(" or ", s2);
          const std::string key = caps(part.substr(s2, orr == std::string::npos ? std::string::npos : orr - s2));
          if (!first_alt) x = c.text(label_f, x + u(3), base, "or", quiet) + u(3);
          first_alt = false;
          x += draw_keycap(c, key_f, int(x), cap_y, cap_h, key.c_str(), ink, ink, true, u(1));
          if (orr == std::string::npos) break;
          s2 = orr + 4;
        }
        if (plus == std::string::npos) break;
        start = plus + 3;
      }
      v = fit_text(action_f, v, r.right() - u(12) - (x + u(12)));
      c.text(action_f, r.right() - u(12) - action_f.measure(v.c_str()), base, v.c_str(), quiet);
    } else {
      const std::string label = caps(field.label);
      const float label_end = c.text(label_f, r.x + u(12), base, label.c_str(), quiet, sp);
      // A long value (the MIDI devices, a file name) is cut short rather than run into the label.
      v = fit_text(value_f, v, r.right() - u(12) - (label_end + u(12)));
      c.text(value_f, r.right() - u(12) - value_f.measure(v.c_str()), base, v.c_str(), ink);
    }
    y += row_h;
  }
  c.set_clip(saved);
}

#if TWILL_PLUGINS
// --- Plugin tracks ----------------------------------------------------------------------------

PluginInstance* App::plugin_instance(const Track& t) {
  PluginHost* host = p_.plugins();
  if (!host || t.instrument != InstrumentType::Plugin || t.plugin.id.empty() || t.plugin.slot == 0) return nullptr;
  auto it = plugins_.find(t.plugin.slot);
  if (it != plugins_.end()) {
    if (it->second.id == t.plugin.id) return it->second.inst.get();
    forget_plugin_screen(it->second.inst.get());
    retired_plugins_.push_back(std::move(it->second));  // the slot plays another plugin now
    retired_plugins_.back().idle = false;
    plugins_.erase(it);
  }
  auto failed = plugin_errors_.find(t.plugin.slot);
  if (failed != plugin_errors_.end()) return nullptr;
  std::string err;
  std::unique_ptr<PluginInstance> inst = host->load(t.plugin.id, t.plugin.path, Engine::kSampleRate, err);
  if (!inst) {
    p_.log("plugin %s: %s", t.plugin.name.c_str(), err.c_str());
    plugin_errors_[t.plugin.slot] = err.empty() ? "it would not load" : err;
    return nullptr;
  }
  if (!t.plugin.state.empty() && !inst->load_state(t.plugin.state))
    p_.log("plugin %s: its saved state was refused", t.plugin.name.c_str());
  p_.log("plugin %s loaded (slot %u)", t.plugin.name.c_str(), unsigned(t.plugin.slot));
  LoadedPlugin lp;
  lp.inst = std::move(inst);
  lp.id = t.plugin.id;
  PluginInstance* raw = lp.inst.get();
  plugins_[t.plugin.slot] = std::move(lp);
  return raw;
}

std::string App::plugin_error(const Track& t) const {
  if (t.plugin.id.empty()) return "";
  auto it = plugin_errors_.find(t.plugin.slot);
  return it == plugin_errors_.end() ? std::string() : it->second;
}

uint32_t App::next_plugin_slot() const {
  uint32_t most = 0;
  for (const Track& t : project_.tracks) most = std::max(most, t.plugin.slot);
  for (const auto& kv : plugins_) most = std::max(most, kv.first);
  for (const auto& kv : plugin_errors_) most = std::max(most, kv.first);
  return most + 1;
}

void App::choose_plugin(int track, const PluginInfo& info) {
  if (track < 0 || track >= int(project_.tracks.size())) return;
  capture_plugin_states();  // the one it played keeps its sound, for an undo
  Track t = project_.tracks[size_t(track)];
  t.instrument = InstrumentType::Plugin;
  t.plugin = PluginSettings{info.id, info.path, info.name, next_plugin_slot(), {}};
  history_.change_track(track, t);
}

void App::plugin_changed() {
  plugin_dirty_ = true;
  last_edit_us_ = p_.micros();
}

bool App::open_plugin_screen(int track) {
  if (screen_.inst || track < 0 || track >= int(project_.tracks.size())) return false;
  PluginInstance* inst = plugin_instance(project_.tracks[size_t(track)]);
  if (!inst || !inst->has_screen()) return false;
  int w = 0, h = 0;
  if (!inst->open_screen(size_.w, size_.h, w, h) || w <= 0 || h <= 0 || w > size_.w || h > size_.h) {
    if (w > 0 && h > 0) inst->close_screen();  // opened at a size that doesn't fit
    message("Its screen wouldn't open");
    return false;
  }
  screen_.inst = inst;
  screen_.w = w;
  screen_.h = h;
  screen_.pixels.assign(size_t(w) * size_t(h), 0);
  screen_.ignored = input_.raw();
  screen_.cleared = false;
  p_.log("plugin screen open: %dx%d", w, h);
  return true;
}

void App::close_plugin_screen() {
  if (!screen_.inst) return;
  screen_.inst->close_screen();
  screen_ = PluginScreen{};
  plugin_changed();  // what was changed on it is saved with the song
  input_.consume_all();  // the buttons it had do nothing here when let go of
  menu_used_ = true;     // nor does the Menu that closed it
  invalidate_all();
}

void App::forget_plugin_screen(const PluginInstance* inst) {
  if (inst && screen_.inst == inst) close_plugin_screen();
}

void App::run_plugin_screen(Canvas& c) {
  if (input_.pressed(kMenu)) {
    close_plugin_screen();
    return;
  }
  screen_.ignored &= input_.raw();  // a button held when it opened is its once let go of
  const uint32_t held = input_.raw() & ~screen_.ignored & ~uint32_t(kMenu);
  bool quit = false;
  const bool drew = screen_.inst->screen_frame(held, screen_.pixels.data(), screen_.w, quit);
  if (quit) {
    close_plugin_screen();
    return;
  }
  // Centred, on black where it draws less than the whole display.
  const int x = (size_.w - screen_.w) / 2, y = (size_.h - screen_.h) / 2;
  c.reset_clip();
  if (!screen_.cleared) {
    screen_.cleared = true;
    c.fill(Rect{0, 0, size_.w, size_.h}, Color::rgb(0));
    c.blit(screen_.pixels.data(), screen_.w, screen_.h, screen_.w, x, y);
  } else if (drew) {
    c.blit(screen_.pixels.data(), screen_.w, screen_.h, screen_.w, x, y);
  }
}

void App::capture_plugin_states() {
  for (Track& t : project_.tracks) {
    if (t.plugin.id.empty()) continue;
    auto it = plugins_.find(t.plugin.slot);
    if (it == plugins_.end() || it->second.id != t.plugin.id) continue;
    std::vector<uint8_t> state;
    if (it->second.inst->save_state(state)) t.plugin.state = std::move(state);
  }
}

void App::retire_plugins() {
  close_plugin_screen();
  for (auto& kv : plugins_) {
    kv.second.idle = false;
    retired_plugins_.push_back(std::move(kv.second));
  }
  plugins_.clear();
  plugin_errors_.clear();
}

// Every frame. Each instance does what it asked to on this thread. One no snapshot plays any more
// is let go of once the engine has (the snapshot after it playing, two callbacks on): told so,
// so it lets go of its notes, and freed when no track names its slot (or it was another song's).
void App::tend_plugins() {
  const uint64_t callbacks = engine_->callbacks();
  auto engine_done = [&](const LoadedPlugin& lp) {
    return lp.idle && engine_->playing_revision() >= lp.idle_snapshot && callbacks >= lp.idle_callbacks + 2;
  };
  // The SDK keeps one set of requests for every instance (a plugin's call on this thread, a new
  // routing of its buttons), taken by the first idle(): the plugin whose screen is open goes first.
  if (screen_.inst) screen_.inst->idle();
  for (auto it = plugins_.begin(); it != plugins_.end();) {
    LoadedPlugin& lp = it->second;
    if (lp.inst.get() != screen_.inst) lp.inst->idle();
    bool played = false, named = false;
    for (const Track& t : project_.tracks)
      if (t.plugin.slot == it->first && t.plugin.id == lp.id) {
        named = true;
        played = played || t.instrument == InstrumentType::Plugin;
      }
    if (played) {
      lp.idle = lp.released = false;
      ++it;
      continue;
    }
    if (!lp.idle) {
      lp.idle = true;
      lp.idle_snapshot = snapshot_counter_;
      lp.idle_callbacks = callbacks;
    }
    if (engine_done(lp) && !named) {
      forget_plugin_screen(lp.inst.get());
      it = plugins_.erase(it);
      continue;
    }
    if (engine_done(lp) && !lp.released) {
      lp.inst->released();
      lp.released = true;
    }
    ++it;
  }
  for (auto it = retired_plugins_.begin(); it != retired_plugins_.end();) {
    if (!it->idle) {
      it->idle = true;
      it->idle_snapshot = snapshot_counter_;
      it->idle_callbacks = callbacks;
    }
    if (engine_done(*it)) it = retired_plugins_.erase(it);
    else ++it;
  }
}
#endif

}  // namespace twill
