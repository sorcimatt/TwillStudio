// The application: owns the project, its undo history and the engine; routes buttons to the
// current view; draws the top bar, the view and the hint bar; autosaves.
//
// Global buttons (design §7): Select + left/right switches view, Select + B undoes, Select + A
// redoes, Select + up/down moves between notes and lanes in the roll, Menu or Select + X opens the
// settings of what the screen shows, Start plays/stops, L or R + Start plays from the cursor, Menu +
// Start quits.
#pragma once
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "app/ClockFollower.h"
#include "app/InputTracker.h"
#include "app/Pointer.h"
#include "app/Theme.h"
#include "app/ViewZoom.h"
#include "app/MidiSender.h"
#include "engine/Resampler.h"
#include "engine/Engine.h"
#include "engine/PlaitsVoice.h"
#include "gfx/Canvas.h"
#include "model/Edit.h"
#include "model/MidiMap.h"
#include "model/Multisample.h"
#include "model/Sf2.h"
#include "platform/Platform.h"

namespace twill {

class ArrangementView;
class InstrumentView;
class MixerView;
class PianoRollView;
class PresetLoader;

// A list of settings shown in a panel on the right; up/down picks one, left/right changes it.
struct InspectorField {
  std::string label;
  std::function<std::string()> value;
  std::function<void(int step, bool coarse)> adjust;  // step is -1 or +1; may be null
  std::function<void()> press = nullptr;               // A; null if A does nothing
  bool heading = false;  // a section title: drawn as one, and the selection passes over it
  bool buttons = false;  // the label is a button combination ("Sel + X"), drawn as keycaps
  ParamId param = kParamNone;  // the mix setting it changes, if it's one (a controller can learn it)
};

struct Hint {
  const char* keys;
  const char* action;
};

class App {
 public:
  enum class View { Arrangement, PianoRoll, Instrument, Mixer };
  static constexpr const char* kAutosaveName = "autosave.twill";

  explicit App(Platform& platform);
  ~App();

  bool start();  // loads the autosave (or the demo song) and opens audio
  void stop();   // saves and closes audio
  // One frame: input, engine hand-off, drawing. Returns false when the app should quit.
  bool frame(const InputState& input, Canvas& canvas);

  // For the views.
  Platform& platform() { return p_; }
  Project& project() { return project_; }
  EditHistory& history() { return history_; }
  Engine& engine() { return *engine_; }
  ArrangementView& arrangement() { return *arrangement_; }
  const Theme& theme() const { return theme_; }
  // A track's own colour (it keeps it when moved), from the theme's set.
  Color track_colour(int track) const {
    return track >= 0 && track < int(project_.tracks.size()) ? theme_.track(int(project_.tracks[size_t(track)].colour))
                                                              : theme_.track(track);
  }
  // App settings, kept in settings.txt beside the projects (not in a project, not undoable).
  bool dark_mode() const { return theme_.dark; }
  void set_dark_mode(bool on);
  // New projects get a made-up two-word name ("Velvet Harbour") instead of "Untitled".
  bool auto_names() const { return auto_names_; }
  void set_auto_names(bool on);
  // Output boost: gain before the master limiter for live playback, for a device that plays
  // quietly (0, 3, 6, 9 or 12 dB). Renders are left as mixed.
  int output_boost_db() const { return boost_db_; }
  void set_output_boost_db(int db);
  // The audio buffer: Low keeps the delay short for playing live (512 frames on a handheld, about
  // 11 ms); Safe doubles it (1024, about 21 ms), for systems that drop out with the short one.
  // Until the user picks one, it's whichever the platform suggests. Changing it reopens the audio.
  bool safe_audio() const { return audio_pref_ < 0 ? p_.prefers_long_audio_buffer() : audio_pref_ == 1; }
  void set_safe_audio(bool on);
  std::string audio_buffer_text() const;  // "Low, 11 ms"
  std::string fresh_song_name();  // one no saved project has
  // A battery readout in the top bar ("73%"), for a handheld. Off until the user turns it on; the
  // menu has the row only where the platform reports a battery. It asks the platform every 5 s.
  bool battery_shown() const { return battery_shown_; }
  void set_battery_shown(bool on);
  // What the top bar shows for the battery now; empty when it's off, or there's no reading.
  std::string battery_text() const { return battery_shown_ ? battery_label(battery_) : std::string(); }
  static std::string battery_label(const PowerInfo& info);  // "73%"; "" if no reading
  static constexpr int kBatteryLow = 15;                    // at or below this, and not charging, it's a warning
  // How often the platform is asked: the charge itself moves in minutes, but a charger plugged in
  // or out should show within a few seconds.
  static constexpr uint64_t kBatteryPollUs = 5000000;
  // Track names: a list of parts to step through ("Drums", "Bass", "Lead"...), and the editor for
  // a name of one's own. Both are undoable.
  static const std::vector<std::string>& role_names();
  static std::string next_role_name(const std::string& name, int step);
  void step_track_name(int track, int step);
  void edit_track_name(int track);
  const InputTracker& input() const { return input_; }
  float u(float units) const { return units * scale_; }
  float scale_value() const { return scale_; }

  // On a computer: the arrangement's and the roll's zoom (ViewZoom.h), kept in settings.txt
  // ("view.*"), and the size of everything ("UI size", a percentage of the screen's own scale).
  int zoom(Zoom z) const { return zoom_[int(z)]; }
  bool set_zoom(Zoom z, int step);  // clamped and kept; false if it didn't change
  int ui_size() const { return ui_size_; }
  void set_ui_size(int percent);  // one of kUiSizes
  static constexpr int kUiSizes[] = {75, 90, 100, 110, 125, 150, 175, 200};
  // A computer keyboard's shortcuts (Platform.h, Command), as they come.
  void command(Command c);
  // The mouse and keys on a computer: Menu > Help, and F1.
  void open_pc_help();
  static constexpr uint64_t kTooltipUs = 600000;  // how long the mouse rests before a tooltip shows
  bool tooltip_shown() const { return !tooltip_lines_.empty(); }
  const std::vector<std::string>& tooltip_lines() const { return tooltip_lines_; }
  std::string with_keys(const std::string& help) const;  // "{A}" as the player's button or key
  int track() const { return track_; }
  // Clipboards: notes (starts relative to the first) from the roll, and a clip from the arrangement.
  std::vector<Note>& note_clipboard() { return note_clipboard_; }
  Clip& clip_clipboard() { return clip_clipboard_; }  // empty (id 0) until something's copied
  void set_track(int t);
  // The clip the piano roll shows for the current track, and where it's placed (null if none).
  const Placement* open_placement() const;
  Clip* open_clip();
  const Clip* open_clip() const { return const_cast<App*>(this)->open_clip(); }
  void open(int track, const Placement& pl);  // makes `pl` the track's open clip
  void show(View v);
  // Moves through the views in order (arrangement, roll, sound, mixer), wrapping round.
  void step_view(int by);
  // The main menu (song files, the song's tempo and key, MIDI, the app's settings, help): Menu or
  // Select + X in the arrangement and mixer, and the last row of the clip's and the track's
  // settings. It's titled kMainMenuTitle, with build_id() beside the title.
  static constexpr const char* kMainMenuTitle = "Main menu";
  static std::string build_id();  // "0.7.0 500fa1e"
  void open_main_menu();
  // Menu, or Select + X: the settings of what the screen shows (the main menu in the arrangement
  // and mixer, the clip in the roll, the track in the sound view), or puts them away if open. The
  // clip's and the track's end with a row that opens the main menu.
  void toggle_screen_menu();
  // App settings kept for other parts (the sample recorder's input, gain...): "rec.*" keys in
  // settings.txt. Empty if never set.
  std::string setting(const std::string& key) const;
  void set_setting(const std::string& key, const std::string& value);
  // A sample being recorded: REC in the top bar, as for recording from MIDI.
  void set_sampling(bool on);
  // Arms or disarms recording from MIDI (the settings panel's "Record from MIDI").
  void toggle_recording();
  // A panel listing every button combination.
  void open_controls();
  void open_quick_start();
  bool quit_menu_open() const { return quit_menu_; }
  std::vector<std::string> quit_menu_items() const;  // as shown, top first
  View view() const { return view_; }

  void audition(int track, int pitch);
  // Y in the views with nothing to select: a note of the track's sound (a kit's first slot, a
  // sample's own note, else middle C).
  void listen(int track);
  // The track's settings panel (X on its header in the arrangement, X in the sound view).
  void open_track_settings(int track);
  // Sound presets and kits (the sound view's Load and Save rows): kits for a kit track, sounds for
  // the rest, in the data folder's kits/ and sounds/. Loading replaces the track's whole sound
  // (copy_sound()) as one undoable edit and plays a note; the list stays open to try the next.
  // A kit's list starts with the factory kit.
  void open_sound_presets(int track);
  void save_sound_preset(int track);  // asks for a name, starting from the track's
  static constexpr const char* kSoundsFolder = "sounds";
  static constexpr const char* kKitsFolder = "kits";
  // A track's sound, as one list: the macro oscillator's engines, then the sampler, then MIDI out.
  // "Engine" in the app means a place in this list.
#if TWILL_PLUGINS
  static constexpr int kNumSounds = PlaitsVoice::kNumEngines + 6;  // the synths, the 4 samplers, MIDI out, Plugin
#else
  static constexpr int kNumSounds = PlaitsVoice::kNumEngines + 5;  // the synths, the 4 samplers, MIDI out
#endif
  static int sound_index(const Track& t);
  static const char* sound_name(const Track& t);
  // The name shown for a track's sound: sound_name(), or "6-op FM: <file>" for one entry standing for
  // the three six-op FM engines when the track plays a DX7 bank file.
  static std::string sound_label(const Track& t);
  // What a track sounds like, for its header and the top bar: the engine, or on a six-op FM engine
  // the DX7 sound itself, "DX7: <patch name> (<bank>)" ("DX7: SOLID BASS (Bass 1)").
  std::string sound_summary(const Track& t);
  // Buttons as named on screen ("A", "Sel+X", "R+Up/Down"): the handheld's names, or the computer
  // keys that stand for them while the player uses a keyboard (A -> X, B -> Z, X -> S, Y -> A, ...).
  std::string key_name(const std::string& buttons) const;
  bool keyboard_labels() const { return keyboard_labels_; }
  void step_sound(int track, int step);  // one undo step; plays a note to hear it
  // The sound one step from `from` (an index as sound_index gives), wrapping, past Plugin where
  // the platform hosts none.
  int next_sound(int from, int step) const;
  // Left/Right presses on the Engine row from a track's sound to the nearest six-op FM (DX7) engine:
  // negative to the left, positive to the right, 0 when already there.
  int presses_to_fm(const Track& t) const;
  void invalidate(const Rect& r);
  void invalidate_all();
  Rect content_rect() const { return content_; }
  // `note`: a few quiet words beside the title (the main menu's build).
  void open_inspector(std::string title, std::vector<InspectorField> fields, std::string note = "");
  bool inspector_open() const { return !inspector_fields_.empty(); }
  // The audio load as the About panel shows it: "45%, peaks 71%" (peaks over the last 3 s).
  std::string load_text();
  const std::string& inspector_title() const { return inspector_title_; }
  int inspector_scroll() const { return inspector_scroll_; }  // first row shown
  void close_inspector();
  int inspector_selection() const { return inspector_sel_; }
  const std::vector<InspectorField>& inspector_fields() const { return inspector_fields_; }
  void select_inspector_row(int row);  // scrolls it into view
  // Where things are, as last drawn, for the pointer (and its tests): a view's tab and the
  // transport in the top bar, a panel's row (empty when it isn't showing), the quit menu's item.
  Rect tab_rect(View v) const { return tab_rects_[int(v)]; }
  Rect transport_rect() const { return transport_rect_; }
  Rect inspector_row_rect(int row) const;
  Rect inspector_rect() const { return inspector_rect_; }
  Rect quit_item_rect(int item) const;
  const PointerTracker& pointer() const { return pointer_; }
  PianoRollView& roll() { return *roll_; }
  MixerView& mixer() { return *mixer_; }
  InstrumentView& instrument() { return *instrument_; }
  void play_from(Tick song_position);  // the song (or, from the roll, the clip's loop) from there
  void start_or_stop();  // Start: the song (the clip, from the roll), or stops it
  // True on the second press of the same thing within four seconds; the first shows `prompt`.
  bool confirm_twice(const char* what, const std::string& prompt);
  void ask_quit();  // the main menu's Quit Twill: on a second press
  void message(const std::string& text, int seconds = 2);  // shown briefly in the hint bar
  // After something is deleted: the message, how to get it back (Select + B), a little longer.
  void message_undoable(const std::string& text);
  const std::string& message_text() const { return message_; }  // the last, for tests
  bool audio_ok() const { return audio_ok_; }
  static constexpr const char* kNoSoundMessage = "No sound: the audio device didn't open (see log.txt)";
  // Adds the project file actions (save, load, new, render) to a settings panel's fields.
  // The settings menu's song, export and MIDI rows.
  void add_song_fields(std::vector<InspectorField>& fields);
  // Get new songs, on a handheld with Syncthing (sync/Sync.h): Syncthing started, the data folder
  // brought up to date both ways with the PC's, Syncthing stopped. Then the songs that came are
  // counted, and the open song, if it changed on the PC and had nothing unsaved here, loaded again.
  bool can_sync() const { return sync_host_ != nullptr; }
  void start_sync();
  SyncJob* sync_job() { return sync_job_.get(); }  // tests step it (NullPlatform: no thread)
  std::string sync_step_text() const;               // the panel's "Now" row
  const std::string& sync_result() const { return sync_result_; }  // "" until a job ends
  void add_render_fields(std::vector<InspectorField>& fields);
  void add_midi_fields(std::vector<InspectorField>& fields);
  // The Output boost setting, in the menu's settings and the mixer's effects panel.
  void add_output_boost_field(std::vector<InspectorField>& fields);
  // The Battery setting, where the platform has a battery.
  void add_battery_field(std::vector<InspectorField>& fields);
  void open_about();  // version, commit and build date
  // A screenshot on request, for a handheld whose screen can't be read from outside: when the file
  // kScreenshotRequest appears in the data folder, the frame on screen is saved as
  // screenshots/screen-N.bmp (the first N not taken) and the request removed. Checked twice a second.
  static constexpr const char* kScreenshotRequest = "screenshot.request";
  static std::vector<uint8_t> encode_bmp(const Canvas& c);  // 24-bit, the whole canvas
  // Project files, in projects/ in the data folder.
  bool save_project_file();
  bool load_project_file(const std::string& name);
  void new_project();
  bool render_song_to_wav();
  // Each track that plays in the mix as its own 32-bit float WAV, with its share of the chorus,
  // delay and reverb but none of the master section, so that they add up to the mix before it:
  // renders/<song> stems/01 Drums.wav and so on, all the same length. Returns how many it wrote.
  int render_stems();
  // The arrangement's notes as renders/<song>.mid (model/MidiFile.h); its path, or "" (and a message).
  std::string render_midi_file();
  std::vector<float> render_offline(const Project& song, bool master);  // the song's length + 3 s
  bool has_unsaved_changes();  // compared with its file in projects/ (true if it has none)

  // Samples, by path (relative to the data folder unless absolute), loaded once and kept while the
  // project uses them: voices and snapshots point into them. Null (with a reason) if it can't be
  // loaded. One the project stops using is freed once the engine has let go of it (see
  // free_unused_samples()); using it again loads it again.
  std::shared_ptr<const SampleData> load_sample(const std::string& path, std::string* error = nullptr);
  size_t loaded_samples() const { return samples_.size(); }
  size_t loaded_sample_bytes() const;
  size_t multisample_bytes(const std::string& preset) const;  // its samples' share of the memory
  // A DX7 32-voice bank file for the six-op FM engines (Track::fm_bank), named as samples are: its
  // voices (kFmBankBytes), read once and kept for the rest of the run (4 KB each), since voices
  // and snapshots point into them. Null (with a reason) if it can't be read.
  const uint8_t* load_fm_bank(const std::string& path, std::string* error = nullptr);
  // A multisample's preset (.dspreset or .sfz), read once with its zones' samples loaded (they're
  // kept while a track uses the preset). It loads in the background: null until it's ready
  // (multisample_loading() says when it's on its way), or null with why if the preset can't be
  // read or its samples would take more memory than the platform allows. Missing samples are left
  // out, and counted in multisample_missing().
  const Multisample* load_multisample(const std::string& path, std::string* error = nullptr);
  bool multisample_loading(const std::string& path) const;  // queued, or loading now
  // The preset loading now: its name, and its samples read so far of how many. False if none.
  bool loading_status(std::string& name, int& done, int& total) const;
  void finish_loading();  // waits until every queued preset has loaded (export, tests)
  int multisample_missing(const std::string& path) const;  // its zones whose samples couldn't load
  // Forgets that a preset couldn't be loaded, so the next load tries again (picked in the browser).
  void retry_multisample(const std::string& path) { multisample_errors_.erase(path); }
  // A preset picked for a track: once it has loaded, the track takes it and its amp envelope (one
  // undo step), and a notice says what in it isn't played. A later pick replaces a waiting one.
  void pick_multisample(int track, const std::string& path);
  // SoundFonts (model/Sf2.h): a file's index, read once and kept (null, with why, if it can't be
  // read; forget_sf2_errors() lets the next call try again, as when the sound picker opens).
  std::shared_ptr<const Sf2Index> sf2_index(const std::string& file, std::string* error = nullptr);
  void forget_sf2_errors() { sf2_index_errors_.clear(); }
  // A SoundFont preset's zones and envelope ("soundfonts/GM.sf2#0:1"), from the index alone: at
  // once, while its samples load in the background (load_multisample).
  bool sf2_preset(const std::string& ref, Multisample& out, std::string& error);
  // A preset as shown: a SoundFont's "GM: Grand Piano", a preset file's name without its folder or
  // extension.
  std::string preset_name(const std::string& path) const;
  // A preset's amp envelope onto the track's (a piano's release matters); the track's to change after.
  static void apply_preset_envelope(Track& t, const Multisample& m);
  // Drops presets waiting to load that no track uses now (a sound tried and passed over in the
  // picker), so running down a list doesn't queue a load for each.
  void drop_unused_loads();
  // When a song opens or the app starts: a multisampler track's SoundFont that isn't in the
  // soundfonts folder is said (in the next frame, after what the opening says itself), and one
  // that is there again is loaded afresh.
  void check_soundfonts();
  // What picking a preset says: its name, or a notice of what in it isn't played. A preset kept in
  // the sound picker before its samples are in says it once they are.
  void preset_notice(int track, const std::string& path, const Multisample& m);
  void notice_when_loaded(int track, const std::string& path) { notice_pick_ = Pick{track, path}; }
  // Memory for samples: what's loaded, and what the platform allows (0: no limit).
  size_t sample_budget() const { return p_.sample_budget(); }
  // A note over the screen, a title and a paragraph, until A or B.
  void show_notice(std::string title, std::string text);
  bool notice_open() const { return !notice_title_.empty(); }
  const std::string& notice_text() const { return notice_text_; }
  void free_unused_samples();  // every frame; checks twice a second

  // A MIDI controller's knobs, faders and buttons (model/MidiMap.h; AppMidiControls.cpp). The map
  // is the app's, kept in midimap.txt in the data folder (not in a song).
  const MidiMap& midi_map() const { return midi_map_; }
  // Select + Y in the sound or mixer view (or on an effect's row): the next knob or fader moved
  // controls the setting selected. Pressed again for the same setting while waiting: the setting's
  // control is forgotten.
  void learn_selected();
  bool learning_midi() const { return learn_.kind != MidiTarget::None; }
  // Whether a knob moves a track's setting (-1: the mix's), for the small mark the sound and mixer
  // views draw beside it: one of its own, or one on the current track's (if `track` is current).
  bool has_knob(int track, ParamId id) const;
  // Main menu > Set up a controller: a step at a time, "move knob 1", "press Play"..., each control
  // learned as it's moved (or skipped), for the ready-made layout: knobs on the current track's
  // sound, faders on track levels, the transport buttons, the track buttons; then a bank button and
  // the knobs and faders again, for a keyboard whose bank buttons switch what they send: the knobs
  // on the same sound settings, the faders on tracks 5-8 (the bank with the lower numbers gets
  // tracks 1-4, whichever the keyboard started on), the bank buttons doing nothing else.
  static constexpr const char* kSetupTitle = "Set up a controller";
  void open_controller_setup();
  bool controller_setup_open() const { return setup_step_ >= 0; }
  int controller_setup_step() const { return setup_step_; }  // -1: closed; past the last: done
  // The last message a controller sent, as the setup shows it ("CC 21 ch 1: 64"); "" if none yet.
  std::string last_midi_text() const;
  bool sustain_down() const { return sustain_; }
  bool loop_off() const { return loop_off_; }
  // The setup's steps, in order: what to move or press, and what it will do.
  struct SetupStep {
    std::string prompt;  // "Move knob 1"
    std::string label;   // "Knob 1"
    MidiTarget target;
    bool button = false;  // a button: a note or a CC pressed; else a knob or fader (a CC)
    int bank = 1;         // 2: after the bank button, the knobs and faders' second bank
    bool also = false;    // a second control for the same thing (MidiMap::add())
  };
  static std::vector<SetupStep> controller_setup_steps();

#if TWILL_PLUGINS
  // Plugin tracks (platform/Plugins.h). Each plays the instance in its slot: loaded the first time
  // a snapshot needs it, with the track's saved state, and kept while the engine may play it, as a
  // sample is. Null when the platform has none, the track has none chosen, or it won't load.
  PluginHost* plugin_host() { return p_.plugins(); }
  PluginInstance* plugin_instance(const Track& t);
  std::string plugin_error(const Track& t) const;  // why it isn't loaded; "" if it is
  // The track plays `info` from now: a new slot, no state yet. One undo step.
  void choose_plugin(int track, const PluginInfo& info);
  // A plugin's own parameter moved (not an edit of the project): the song is saved, as after one.
  void plugin_changed();
  // The track's plugin's own screen (PluginInstance::has_screen), over the whole display with the
  // buttons its, until Menu (or the plugin asks to close it). The music plays on meanwhile. False
  // if it has none or won't open it.
  bool open_plugin_screen(int track);
  bool plugin_screen_open() const { return screen_.inst != nullptr; }
  void close_plugin_screen();
#endif

 private:
  void handle_global();
  // The quit menu, where Menu is for quitting (Platform::menu_quits: sndstation): over whatever
  // shows, a plugin's screen too, until A on an item, B or Menu.
  struct QuitItem {
    std::string label;
    enum Action { Back, Sleep, Quit } action;
  };
  bool quit_menu_ = false;
  int quit_sel_ = 0;
  std::vector<QuitItem> quit_items_;
  void open_quit_menu();
  void close_quit_menu();
  void handle_quit_menu();
  void draw_quit_menu(Canvas& c);
  void screenshot_if_asked(const Canvas& c);
  uint64_t screenshot_checked_us_ = 0;
  void handle_inspector();
  void step_inspector(int dir);  // to the next row that isn't a heading, wrapping round

  // The pointer (a mouse, a touch screen; app/Pointer.h): the panels and the top bar are here, the
  // views have their own. Nothing tells of it, on screen or in the help: the buttons are the way
  // to work, and this is for a desktop or a browser where a mouse is to hand.
  void handle_pointer();
  void pointer_inspector(const Gesture& g);
  void pointer_quit_menu(const Gesture& g);
  bool pointer_top_bar(const Gesture& g);  // true if it was on the top bar
  void pointer_view(const Gesture& g);     // the view showing
  int inspector_row_at(int x, int y) const;  // -1: none
  Rect quit_menu_rect() const;
  void do_quit_item();  // the quit menu's selected item
  PointerTracker pointer_;
  Rect tab_rects_[4], transport_rect_;
  Rect inspector_list_;  // where the panel's rows were drawn
  int inspector_row_h_ = 1;
  enum class PanelDrag { None, Adjust, Scroll, Off } panel_drag_ = PanelDrag::Off;
  int panel_drag_row_ = -1;
  bool tap_acted_ = false;  // the last press did a row's job: its double click's second is dropped
  void step_ui_size(int by);  // to the next UI size up (or down), saying so
  float ui_wheel_ = 0;
  // A computer's mouse resting on something: after a moment, a tooltip of what it is (the views'
  // tooltip_at: a title line, then text to wrap). Hidden as soon as the mouse moves or is pressed.
  void update_hover(const std::vector<PointerEvent>& events, uint64_t now);
  void hide_tooltip();
  // A file dropped on a computer's window (see AppDrop.cpp): a song opened, a DX7 bank or a sample
  // onto the current track. Banks and samples from elsewhere are copied into the data folder first.
  void take_dropped(const std::string& path);
  std::string copy_into_data(const std::string& path, const char* folder, std::string& error);
  void draw_tooltip(Canvas& c);
  std::vector<std::string> tooltip_at(int x, int y);
  int hover_x_ = -1, hover_y_ = -1;
  uint64_t hover_us_ = 0;
  bool mouse_down_ = false, tooltip_tried_ = false;
  std::vector<std::string> tooltip_lines_;  // as drawn: wrapped; the first is the title
  Rect tooltip_rect_;        // Ctrl + wheel on the mixer or the sound page: what's left below a step
  bool pan_drag_ = false;  // a computer's middle button dragging the roll or the arrangement
  bool pointer_computer(const Gesture& g);  // what only a computer's mouse does; true: taken
  bool press_was_selected_ = false;  // the row pressed was selected already (its tap may act)
  bool press_acted_ = false;         // the press did the row's job (its tap doesn't)
  float panel_drag_acc_ = 0, wheel_acc_ = 0;

  void pump_loads();  // takes a finished preset load, and starts the next
  void apply_pick(int track, const std::string& path, const Multisample& m);
  std::string soundfont_warning_;  // check_soundfonts' message, shown in the next frame
  void draw_notice(Canvas& c);
  void sync_engine();
  void autosave(bool force);
  void layout(const Canvas& c);
  void draw(Canvas& c);
  void draw_top_bar(Canvas& c);
  void draw_hint_bar(Canvas& c);
  void draw_inspector(Canvas& c);
  // A panel's sheet, shadow and title; returns the y below the title's rule.
  int draw_panel_frame(Canvas& c, const char* title);
  void validate_open_clips();
  void replace_project(Project p);
  // Asks for a second press within a few seconds before discarding unsaved work.
  bool confirm_discard(const char* what);
  void handle_name_edit();
  void handle_midi();
  // MIDI controls (AppMidiControls.cpp).
  void load_midi_map();
  void save_midi_map();
  void set_midi_mapping(const MidiMapping& m, bool also = false);  // into the map, saved; also: add()
  bool learn_feed(const MidiMessage& m);  // true: taken by Learn
  bool ignored(const MidiMessage& m) const;  // a knob's twin, learned as nothing
  void watch_twin(const MidiMessage& m);
  bool take_twin(const MidiMessage& m);    // true: the twin of the control just learned
  int setup_bank_step() const;  // the setup's bank button step; -1 if none
  void setup_order_banks();     // the faders' bank with the lower numbers on tracks 1-4
  bool setup_feed(const MidiMessage& m);  // true: taken by the setup
  void setup_next();                      // the step after this one (or done)
  void setup_panel();                     // its rows, as the steps stand
  bool midi_control(const MidiMessage& m);  // a mapped control; true: taken, not played
  void midi_value(size_t mapping, const MidiMessage& m);
  void midi_action(MidiAction a);
  void midi_live(const MidiMessage& m, bool to_midi_out);  // the pedal, the pitch wheel
  void pedal_up();                        // notes held by the pedal let go (a few a frame)
  // The pedal up and the pitch wheel centred, whatever the keyboard last said: all notes off (CC
  // 120 or 123, a keyboard's panic), another song. A pedal that never came up can't hold notes on.
  void reset_live_midi();
  bool pedal_release_ = false;     // pedal_up() has notes still to let go
  MidiMap midi_map_;
  std::vector<Pickup> pickups_;  // per mapping in midi_map_.list
  MidiTarget learn_;             // waiting for a control for this (None: not learning)
  std::string learn_name_;
  uint64_t learn_until_us_ = 0;
  std::vector<SetupStep> setup_steps_;
  // Twins ignored in this setup (take_twin()), with the step their control was learned in.
  std::vector<std::pair<MidiSource, int>> setup_twins_;
  std::vector<MidiSource> setup_got_;  // per step: what it learned (number -1: skipped / not yet)
  int setup_step_ = -1;
  // The button just learned in the setup, still down: its release may be a second 127.
  MidiSource setup_down_{MidiSource::Cc, -1, -1};
  int64_t setup_down_us_ = 0;
  MidiMessage last_in_;
  // The control just learned, watched a moment for its twin from another port (take_twin()).
  MidiMessage twin_of_;  // its latest message
  int64_t twin_us_ = 0, twin_start_us_ = 0;
  std::vector<bool> twin_values_ = std::vector<bool>(128, false);  // the values it has sent meanwhile
  bool twin_watch_ = false;
  bool have_last_in_ = false;
  bool sustain_ = false;
  std::vector<int8_t> pedal_held_ = std::vector<int8_t>(128, -1);  // the track a note let go of while the pedal is down sounds on; -1
  float bend_ = 0;                 // the pitch wheel, in semitones
  int bend_track_ = -1;            // the track it bends (the current one when it moved)
  bool loop_off_ = false;          // a controller's Loop button turned the loop off
  int keys_channel_ = 0;           // the channel keys were last played on (most keyboards: 1)
  // midimap.txt as last read or written: it's read again when it changes on disk (Syncthing brings
  // one learned on the other device), and before every change, so neither device's overwrites the
  // other's.
  std::string midi_map_text_;
  uint64_t midi_map_checked_us_ = 0;
  void refresh_midi_map();
  // Following an external clock: the engine's tempo, nudged to keep it in step with the master.
  void follow_clock();
  int64_t midi_now_us() const;  // the clock incoming MIDI is stamped with
  ClockFollower clock_in_;
  double tempo_override_ = 0;  // sent to the engine; 0: the project's
  double phase_error_ = 0;     // beats the engine is ahead of the master, smoothed
  int output_latency_ = 0;     // frames from rendering to the speaker
  int block_frames_ = 256;
  int audio_pref_ = -1;  // the Audio buffer the user chose: 0 Low, 1 Safe, -1 not chosen
  bool open_audio();  // with the buffer the setting asks for; logs what the device gave
  void load_settings();
  bool auto_names_ = true;
  bool quick_start_seen_ = false;     // settings.txt "quickstart=seen"
  bool quick_start_pending_ = false;  // open it on the next frame (after layout)
  int boost_db_ = 0;
  bool battery_shown_ = false;
  PowerInfo battery_;               // the platform's last answer
  uint64_t battery_poll_us_ = ~0ull;  // when it was asked; never, to start
  void poll_battery(uint64_t now);  // asks, and redraws the top bar if the readout changed
  uint32_t names_made_ = 0;
  void save_settings();
  // Recording from MIDI into the open clip (Select + X arms it).
  bool recording_ = false;
  bool sampling_ = false;
  std::map<std::string, std::string> settings_more_;  // setting(): "rec.*"
  struct HeldNote {
    uint8_t pitch;
    uint32_t note_id;
    Tick start;  // clip time
  };
  std::vector<HeldNote> held_notes_;
  void draw_name_edit(Canvas& c);

  Platform& p_;
  bool enter_labels_ = false;     // key_name() names Enter for A: a list is open (set_enter_chooses)
  bool keyboard_labels_ = false;  // key_name() names keys: p_.keyboard_labels() as of this frame
  Theme theme_;
  Project project_;
  EditHistory history_{project_};
  std::unique_ptr<Engine> engine_;
  std::unique_ptr<MidiSender> midi_sender_;  // after engine_: it reads the engine
  // Get new songs: the job (which uses the host) goes first.
  std::unique_ptr<SyncHost> sync_host_;
  std::unique_ptr<SyncJob> sync_job_;
  std::map<std::string, uint64_t> sync_before_;  // projects/*.twill: a fingerprint of each, at the start
  std::string sync_song_;                        // the open song's file name (no .twill), at the start
  bool sync_song_clean_ = false;                 // it matched its file then
  bool sync_panel_ = false;                      // the panel showing is the job's (B stops the job)
  bool sync_reported_ = true;                    // the job's end has been dealt with
  std::string sync_result_;
  void open_sync_panel();
  void poll_sync();  // each frame: the job's end
  std::map<std::string, uint64_t> project_fingerprints();
  std::unique_ptr<ArrangementView> arrangement_;
  std::unique_ptr<PianoRollView> roll_;
  std::unique_ptr<InstrumentView> instrument_;
  std::unique_ptr<MixerView> mixer_;
  std::map<std::string, std::shared_ptr<const SampleData>> samples_;
  std::map<std::string, std::string> sample_errors_;  // so a missing file isn't retried every frame
  std::map<std::string, std::vector<uint8_t>> fm_banks_;  // never erased: voices point into them
  std::map<std::string, std::string> fm_bank_errors_;
#if TWILL_PLUGINS
  struct LoadedPlugin {
    std::unique_ptr<PluginInstance> inst;
    std::string id;
    bool idle = false, released = false;  // in no snapshot since idle_snapshot; told so
    uint64_t idle_snapshot = 0, idle_callbacks = 0;
  };
  std::map<uint32_t, LoadedPlugin> plugins_;         // by slot
  std::vector<LoadedPlugin> retired_plugins_;        // another song's, freed once the engine let go
  std::map<uint32_t, std::string> plugin_errors_;    // by slot: not tried again every snapshot
  bool plugin_dirty_ = false;                        // a parameter moved since the last autosave
  void capture_plugin_states();                      // into project_, before it is written
  void tend_plugins();                               // every frame: idle(), and what nothing plays
  void retire_plugins();                             // a new song: every instance let go of
  uint32_t next_plugin_slot() const;
  struct PluginScreen {
    PluginInstance* inst = nullptr;  // null: none open
    int w = 0, h = 0;                // the size it draws at
    std::vector<uint32_t> pixels;    // its last frame
    uint32_t ignored = 0;            // held when it opened: not its until let go of
    bool cleared = false;            // the display is blanked round it
  } screen_;
  void run_plugin_screen(Canvas& c);  // a frame of it: its buttons, then what it drew
  void forget_plugin_screen(const PluginInstance* inst);  // closed first if `inst` is its plugin
#endif
  std::map<std::string, std::shared_ptr<Multisample>> multisamples_;
  std::map<std::string, std::shared_ptr<const Sf2Index>> sf2_indexes_;
  std::map<std::string, std::string> sf2_index_errors_;
  std::map<std::string, std::string> multisample_errors_;
  std::map<std::string, int> multisample_missing_;
  std::unique_ptr<PresetLoader> loader_;
  std::deque<std::string> load_queue_;
  struct Pick {
    int track = -1;
    std::string path;
  } pick_, notice_pick_;
  uint64_t loads_done_ = 0, synced_loads_ = ~0ull;  // a finished load changes what the engine plays
  uint64_t load_redraw_us_ = 0;
  std::string notice_title_, notice_text_;
  // Loaded samples the project no longer uses, waiting for the engine to let go of them: the
  // snapshot it must be playing, and the callback count it must pass (two on from when nothing else
  // held the sample, so a preview that was playing it has stopped).
  struct UnusedSample {
    uint64_t snapshot = 0, callbacks = 0;
  };
  std::map<std::string, UnusedSample> unused_samples_;
  uint64_t unused_checked_us_ = 0;
  InputTracker input_;
  float scale_ = 1;
  float platform_scale_ = 1;  // the platform's own, which scale_ follows (times ui_size_)
  int ui_size_ = 100;
  int zoom_[int(Zoom::kCount)] = {};
  View view_ = View::Arrangement;
  int track_ = 0;
  std::vector<Placement> open_;  // per track: the placement the roll shows (clip_id 0: none)

  uint64_t synced_revision_ = ~0ull;
  uint64_t transport_changes_ = 0, synced_transport_ = ~0ull, snapshot_counter_ = 0;
  uint64_t saved_revision_ = 0, last_edit_us_ = 0;
  uint64_t last_revision_seen_ = 0;
  bool quit_ = false;

  // Layout and drawing.
  Size size_;
  Rect top_bar_, content_, hint_bar_, inspector_rect_;
  bool inspector_live_ = false;  // its values change by themselves (the About panel's audio load)
  uint64_t live_redraw_us_ = 0;
  uint64_t last_midi_in_us_ = 0;  // when a MIDI keyboard last sent anything
  bool awake_ = false;            // the platform has been asked to keep the device awake
  float load_peaks_[6] = {};     // the engine's peak load, a slot per half second
  int load_slot_ = 0;
  std::vector<Rect> dirty_;
  std::string top_text_cache_, hint_cache_;
  std::string message_;
  bool audio_ok_ = true;
  Resampler out_rs_;  // the audio thread's: 48 kHz to a device at another rate  // the output opened: without it, the song can't play (its clock is the audio)
  uint64_t message_until_us_ = 0;

  // Name editing (a character at a time, with the d-pad).
  bool name_edit_ = false;
  std::string typed_;   // this frame's typing from a computer keyboard, for the name editor
  int erase_back_ = 0;  // and its Backspaces
  int name_track_ = -1;  // the track being named; -1: the song
  bool name_sound_ = false;  // naming a sound preset (or kit) of name_track_'s, to save it
  void load_sound_preset(int track, const Track& sound, const std::string& name);
  bool write_sound_preset(int track, const std::string& name);  // false: not saved (asked first)
  std::string name_draft_;
  int name_cursor_ = 0;
  // Discard confirmations.
  std::string confirm_what_;
  uint64_t confirm_until_us_ = 0;

  // Inspector.
  std::string inspector_title_, inspector_note_;
  std::vector<InspectorField> inspector_fields_;
  // Notes from a MIDI keyboard passed on to a MIDI Out track: where each one went, for its note off.
  struct LiveOut {
    int8_t channel = -1;
    int32_t source = -1;
  };
  LiveOut live_out_[128];
  int inspector_sel_ = 0;
  uint32_t voices_stolen_seen_ = 0;
  uint64_t voices_full_until_us_ = 0;  // "Voices full" shows in the top bar until then
  int inspector_scroll_ = 0;
  bool menu_used_ = false;
  bool menu_panel_ = false;  // the panel open came from tapping Menu: another tap closes it  // another button went with Menu (Menu + Start quits), so no panel
  std::vector<Note> note_clipboard_;
  Clip clip_clipboard_;  // first row shown, when the fields don't all fit
};

}  // namespace twill
