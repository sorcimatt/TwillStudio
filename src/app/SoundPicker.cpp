#include "app/SoundPicker.h"

#include <algorithm>
#include <cctype>
#include <map>

#include "app/App.h"
#include "app/FactorySounds.h"
#include "engine/PlaitsVoice.h"
#include "model/FmBank.h"
#include "model/Sf2.h"
#include "plaits/resources.h"  // the six-op FM engines' built-in banks

namespace twill {
namespace {

constexpr const char* kBanksFolder = "banks/";
constexpr const char* kCategoriesFolder = "banks/Categories/";

// "Synth & Lead 01" -> "Synth & Lead": the category a bank file belongs to.
std::string category_of(const std::string& title) {
  size_t end = title.size();
  while (end > 0 && std::isdigit(static_cast<unsigned char>(title[end - 1]))) --end;
  while (end > 0 && title[end - 1] == ' ') --end;
  return end > 0 ? title.substr(0, end) : title;
}

std::string count(size_t n, const char* one, const char* many) {
  return std::to_string(n) + " " + (n == 1 ? one : many);
}

// A DX7 bank's list, not read yet.
PickerGroup bank_group(const std::string& label, const std::string& path, int engine) {
  PickerGroup g;
  g.label = label;
  g.fm_bank = path;
  g.fm_engine = engine;
  return g;
}

// The bank files and folders (that have some, somewhere in them) in `dir` (relative to the data
// folder, ends with '/'), by name: folders first. Three folders deep at most.
std::vector<PickerGroup> bank_tree(Platform& p, const std::string& dir, int depth) {
  std::vector<PickerGroup> out;
  std::vector<Platform::DirEntry> entries;
  if (!p.list_dir((p.data_dir() + dir).c_str(), entries)) return out;
  std::sort(entries.begin(), entries.end(), [](const Platform::DirEntry& a, const Platform::DirEntry& b) {
    return a.is_dir != b.is_dir ? a.is_dir : a.name < b.name;
  });
  for (const Platform::DirEntry& e : entries) {
    if (e.name.empty() || e.name[0] == '.') continue;
    if (e.is_dir) {
      if (depth >= 3) continue;
      PickerGroup g;
      g.label = e.name;
      g.groups = bank_tree(p, dir + e.name + "/", depth + 1);
      if (g.groups.empty()) continue;
      g.right = count(g.groups.size(), "bank", "banks");
      for (const PickerGroup& sub : g.groups)
        if (!sub.is_bank()) g.right = "folder";
      out.push_back(std::move(g));
    } else if (is_fm_bank_file(e.name)) {
      out.push_back(bank_group(fm_bank_title(e.name), dir + e.name, 2));
    }
  }
  return out;
}

// The sixteen General MIDI families, eight programs each.
const char* const kGmFamilies[16] = {"Piano",  "Chromatic percussion", "Organ",      "Guitar",
                                     "Bass",   "Strings",              "Ensemble",   "Brass",
                                     "Reed",   "Pipe",                 "Synth lead", "Synth pad",
                                     "Synth effects", "Ethnic",        "Percussive", "Sound effects"};

}  // namespace

bool read_picker_bank(App& app, PickerGroup& g) {
  if (!g.is_bank() || g.read) return !g.items.empty();
  g.read = true;
  const uint8_t* bank = g.fm_bank.empty() ? plaits::fm_patches_table[std::max(0, std::min(2, g.fm_engine - 2))]
                                          : app.load_fm_bank(g.fm_bank);
  if (!bank) return false;
  for (int i = 0; i < kFmBankVoices; ++i) {
    const std::string name = fm_voice_name(bank, i);
    if (name.empty() || name == "(empty)") continue;
    PickerItem it;
    it.kind = PickerItem::Kind::Dx7;
    it.label = name;
    it.where = "#" + std::to_string(i + 1);
    it.engine = g.fm_engine;
    it.bank = g.fm_bank;
    it.patch = i;
    g.items.push_back(it);
  }
  g.right = count(g.items.size(), "sound", "sounds");
  return !g.items.empty();
}

std::vector<PickerGroup> sound_picker_groups(App& app) {
  std::vector<PickerGroup> groups;
  Platform& p = app.platform();

  // DX7 sounds by kind, from the category banks: a kind of one bank is that bank's list, of more a
  // list of its banks.
  {
    std::vector<Platform::DirEntry> files;
    std::map<std::string, std::vector<std::string>> by_category;  // category -> bank files
    if (p.list_dir((p.data_dir() + kCategoriesFolder).c_str(), files))
      for (const Platform::DirEntry& f : files)
        if (!f.is_dir && is_fm_bank_file(f.name)) by_category[category_of(fm_bank_title(f.name))].push_back(f.name);
    static const char* const kOrder[] = {"Bass",           "Piano & Keys",  "Organ",        "Plucked & Guitar",
                                         "Bells & Mallets", "Pads & Strings", "Brass & Winds", "Synth & Lead",
                                         "Drums & Percussion", "Effects",   "Fading tones"};
    std::vector<std::string> order(std::begin(kOrder), std::end(kOrder));
    for (const auto& c : by_category)
      if (std::find(order.begin(), order.end(), c.first) == order.end()) order.push_back(c.first);
    PickerGroup kinds;
    kinds.label = "DX7 sounds by kind";
    kinds.about = "Every DX7 bank sorted by the kind of sound it holds: basses, pianos, pads, brass...";
    for (const std::string& cat : order) {
      auto found = by_category.find(cat);
      if (found == by_category.end()) continue;
      std::vector<std::string> names = found->second;
      std::sort(names.begin(), names.end());
      if (names.size() == 1) {
        kinds.groups.push_back(bank_group(cat, std::string(kCategoriesFolder) + names[0], 2));
        continue;
      }
      PickerGroup g;
      g.label = cat;
      for (const std::string& file : names)
        g.groups.push_back(bank_group(fm_bank_title(file), std::string(kCategoriesFolder) + file, 2));
      g.right = count(g.groups.size(), "bank", "banks");
      kinds.groups.push_back(std::move(g));
    }
    kinds.right = count(kinds.groups.size(), "kind", "kinds");
    if (!kinds.groups.empty()) groups.push_back(std::move(kinds));
  }

  // DX7 banks: Twill's own three, then the banks folder's, by folder.
  {
    PickerGroup banks;
    banks.label = "DX7 banks";
    banks.about = "Every DX7 bank by folder: the three that come with Twill, then the banks folder's.";
    PickerGroup own;
    own.label = "Twill's own";
    own.about = "The three DX7 banks that come with Twill.";
    for (int b = 0; b < 3; ++b) own.groups.push_back(bank_group("Twill's own " + std::to_string(b + 1), "", 2 + b));
    own.right = "3 banks";
    banks.groups.push_back(std::move(own));
    for (PickerGroup& g : bank_tree(p, kBanksFolder, 1)) banks.groups.push_back(std::move(g));
    banks.right = "by folder";
    groups.push_back(std::move(banks));
  }

  // The other synth engines.
  PickerGroup engines;
  engines.label = "Synth engines";
  engines.about = "Twill's other synths, each a sound of its own: its knobs then shape it.";
  for (int e = 0; e < PlaitsVoice::kNumEngines; ++e) {
    if (e >= 2 && e <= 4) continue;
    PickerItem it;
    it.kind = PickerItem::Kind::Engine;
    it.label = PlaitsVoice::engine_name(e);
    it.engine = e;
    engines.items.push_back(it);
  }
  engines.right = count(engines.items.size(), "engine", "engines");
  groups.push_back(std::move(engines));

  // The sampler's four engines (since 0.9.0 each is an entry of the Engine row).
  PickerGroup sampler;
  sampler.label = "Sampler: drums, samples";
  sampler.about = "Plays recordings: a drum kit, one sample, a sample cut in slices, or many samples across the keys.";
  const std::pair<SamplerMode, const char*> modes[] = {{SamplerMode::Kit, "Drum kit"},
                                                       {SamplerMode::Single, "Sampler"},
                                                       {SamplerMode::Slice, "Slicer"},
                                                       {SamplerMode::Multi, "Multisampler"}};
  for (const auto& [mode, label] : modes) {
    PickerItem it;
    it.kind = PickerItem::Kind::Sampler;
    it.label = label;
    it.mode = mode;
    sampler.items.push_back(it);
  }
  groups.push_back(std::move(sampler));

  // SoundFonts: a list for each .sf2 in the soundfonts folder, its presets by bank and program; a
  // big one (a General MIDI set) by instrument family, its drum kits apart.
  {
    std::vector<Platform::DirEntry> fonts;
    std::vector<std::string> names;
    if (p.list_dir((p.data_dir() + kSoundFontsFolder).c_str(), fonts))
      for (const Platform::DirEntry& f : fonts)
        if (!f.is_dir && is_sf2_file(f.name)) names.push_back(f.name);
    std::sort(names.begin(), names.end());
    app.forget_sf2_errors();  // a file put right since is read again
    PickerGroup sf;
    sf.label = "SoundFonts";
    sf.about = "The .sf2 files in the soundfonts folder, each with its instruments.";
    for (const std::string& name : names) {
      const std::string file = std::string(kSoundFontsFolder) + "/" + name;
      PickerGroup g;
      g.label = name.substr(0, name.size() - 4);
      std::string err;
      std::shared_ptr<const Sf2Index> index = app.sf2_index(file, &err);
      if (!index) {
        g.label += " (can't be read)";
        g.action.kind = PickerItem::Kind::SoundFontNote;
        g.action.where = err;
        sf.groups.push_back(std::move(g));
        continue;
      }
      std::vector<Sf2Preset> presets = index->presets;
      std::stable_sort(presets.begin(), presets.end(), [](const Sf2Preset& a, const Sf2Preset& b) {
        return a.bank != b.bank ? a.bank < b.bank : a.program < b.program;
      });
      std::vector<PickerItem> items;
      for (const Sf2Preset& pr : presets) {
        PickerItem it;
        it.kind = PickerItem::Kind::SoundFont;
        it.label = pr.name.empty() ? "Preset " + std::to_string(pr.program + 1) : pr.name;
        it.where = pr.bank == 128 ? "drums " + std::to_string(pr.program + 1)
                   : pr.bank == 0 ? "#" + std::to_string(pr.program + 1)
                                  : "bank " + std::to_string(pr.bank) + " #" + std::to_string(pr.program + 1);
        it.bank = sf2_preset_ref(file, pr.bank, pr.program);
        it.patch = pr.bank == 128 ? -1 : pr.program;  // its family, below
        items.push_back(it);
      }
      g.right = count(items.size(), "sound", "sounds");
      if (items.size() <= 40) {
        g.items = std::move(items);
      } else {
        PickerGroup family[17];
        for (int f = 0; f < 16; ++f) family[f].label = kGmFamilies[f];
        family[16].label = "Drum kits";
        for (PickerItem& it : items) family[it.patch < 0 ? 16 : std::min(15, it.patch / 8)].items.push_back(it);
        for (PickerGroup& f : family)
          if (!f.items.empty()) {
            f.right = count(f.items.size(), "sound", "sounds");
            g.groups.push_back(std::move(f));
          }
      }
      for (PickerItem& it : g.items) it.patch = 0;
      for (PickerGroup& f : g.groups)
        for (PickerItem& it : f.items) it.patch = 0;
      sf.groups.push_back(std::move(g));
    }
    if (names.empty()) {
      sf.label = "SoundFonts: none yet";
      sf.action.kind = PickerItem::Kind::SoundFontNote;
      sf.action.where = "Put .sf2 files in the soundfonts folder (TwillStudio/soundfonts) to play them here";
      sf.about = sf.action.where + ".";
    } else {
      sf.right = count(sf.groups.size(), "file", "files");
    }
    groups.push_back(std::move(sf));
  }

  PickerGroup midi;
  midi.label = "MIDI out: an external synth";
  midi.action.kind = PickerItem::Kind::MidiOut;
  midi.about = "The track plays a synth plugged in by MIDI, instead of a sound of Twill's.";
  groups.push_back(std::move(midi));
  PickerGroup files_group;
  files_group.label = "DX7: a bank file...";
  files_group.action.kind = PickerItem::Kind::BankFiles;
  files_group.about = "Opens the file list, to choose any DX7 bank file (.syx). Its sounds are then on the Patch row.";
  groups.push_back(std::move(files_group));
  return groups;
}

void apply_picker_item(Track& t, const PickerItem& item) {
  switch (item.kind) {
    case PickerItem::Kind::Dx7:
      t.instrument = InstrumentType::Macro;
      t.macro.engine = item.engine;
      t.fm_bank = item.bank;
      t.macro.harmonics = (item.patch + 0.5f) / 32.0f / 1.02f;  // the middle of the patch's step
      break;
    case PickerItem::Kind::Engine:
      t.instrument = InstrumentType::Macro;
      t.macro.engine = item.engine;
      break;
    case PickerItem::Kind::Sampler:
      t.instrument = InstrumentType::Sampler;
      t.sampler.mode = item.mode;
      // A drum kit with no drums yet starts as the factory kit, as on the Engine row.
      if (t.sampler.mode == SamplerMode::Kit &&
          std::all_of(std::begin(t.sampler.kit), std::end(t.sampler.kit), [](const KitSlot& k) { return k.sample.empty(); }))
        load_factory_kit(t.sampler);
      break;
    case PickerItem::Kind::SoundFont:
      t.instrument = InstrumentType::Sampler;
      t.sampler.mode = SamplerMode::Multi;
      t.sampler.preset = item.bank;
      break;
    case PickerItem::Kind::MidiOut: t.instrument = InstrumentType::MidiOut; break;
    case PickerItem::Kind::BankFiles:
    case PickerItem::Kind::SoundFontNote: break;
  }
}

PickerGroup* picker_group_at(std::vector<PickerGroup>& groups, const std::vector<int>& path) {
  std::vector<PickerGroup>* list = &groups;
  PickerGroup* g = nullptr;
  for (int i : path) {
    if (i < 0 || i >= int(list->size())) return nullptr;
    g = &(*list)[size_t(i)];
    list = &g->groups;
  }
  return g;
}

namespace {

bool is_dx7(const Track& t) { return t.instrument == InstrumentType::Macro && t.macro.engine >= 2 && t.macro.engine <= 4; }

}  // namespace

bool picker_item_plays(const Track& t, const PickerItem& it) {
  switch (it.kind) {
    case PickerItem::Kind::SoundFont:
      return t.instrument == InstrumentType::Sampler && t.sampler.mode == SamplerMode::Multi && t.sampler.preset == it.bank;
    case PickerItem::Kind::Sampler:
      // A SoundFont track is a multisampler too, but it's found in its own list.
      return t.instrument == InstrumentType::Sampler && t.sampler.mode == it.mode &&
             !(it.mode == SamplerMode::Multi && is_sf2_ref(t.sampler.preset));
    case PickerItem::Kind::Engine: return t.instrument == InstrumentType::Macro && t.macro.engine == it.engine;
    case PickerItem::Kind::Dx7:
      return is_dx7(t) && fm_patch_index(t) == it.patch && t.fm_bank == it.bank &&
             (!it.bank.empty() || t.macro.engine == it.engine);
    default: return false;
  }
}

namespace {

bool plays(const Track& t, const PickerItem& it) { return picker_item_plays(t, it); }

bool find_in(App& app, std::vector<PickerGroup>& list, const Track& t, std::vector<int>& path, int& item) {
  for (int g = 0; g < int(list.size()); ++g) {
    PickerGroup& pg = list[size_t(g)];
    path.push_back(g);
    if (pg.is_bank()) {
      // Only the bank it plays is read.
      if (is_dx7(t) && t.fm_bank == pg.fm_bank && (!pg.fm_bank.empty() || t.macro.engine == pg.fm_engine)) {
        read_picker_bank(app, pg);
        for (int i = 0; i < int(pg.items.size()); ++i)
          if (plays(t, pg.items[size_t(i)])) {
            item = i;
            return true;
          }
      }
    } else if (!pg.items.empty()) {
      for (int i = 0; i < int(pg.items.size()); ++i)
        if (plays(t, pg.items[size_t(i)])) {
          item = i;
          return true;
        }
    } else if (!pg.groups.empty()) {
      if (find_in(app, pg.groups, t, path, item)) return true;
    } else if (pg.action.kind == PickerItem::Kind::MidiOut && t.instrument == InstrumentType::MidiOut) {
      item = -1;
      return true;
    }
    path.pop_back();
  }
  return false;
}

}  // namespace

void find_in_picker(App& app, std::vector<PickerGroup>& groups, const Track& t, std::vector<int>& path, int& item) {
  path.clear();
  item = -1;
  if (!find_in(app, groups, t, path, item)) path.clear(), item = -1;
}

}  // namespace twill
