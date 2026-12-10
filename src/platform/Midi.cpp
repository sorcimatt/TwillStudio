#include "platform/Midi.h"

#include <cstdlib>
#include <cstring>

namespace twill {

namespace {
// Data bytes that follow a status byte.
int data_bytes(uint8_t status) {
  switch (status & 0xF0) {
    case 0xC0: case 0xD0: return 1;  // program change, channel pressure
    case 0xF0:
      switch (status) {
        case 0xF1: case 0xF3: return 1;  // time code quarter frame, song select
        case 0xF2: return 2;             // song position
        default: return 0;
      }
    default: return 2;
  }
}
}  // namespace

int MidiMessage::size() const { return 1 + data_bytes(status); }

bool unpack_short_midi(uint32_t packed, MidiMessage& out) {
  const uint8_t status = uint8_t(packed & 0xFF);
  if (!(status & 0x80) || status == 0xF0 || status == 0xF7) return false;
  out = MidiMessage{};
  out.status = status;
  const int n = data_bytes(status);
  if (n >= 1) out.data1 = uint8_t((packed >> 8) & 0x7F);
  if (n >= 2) out.data2 = uint8_t((packed >> 16) & 0x7F);
  return true;
}

uint32_t pack_short_midi(const MidiMessage& m) {
  const int n = data_bytes(m.status);
  return uint32_t(m.status) | (n >= 1 ? uint32_t(m.data1 & 0x7F) << 8 : 0u) | (n >= 2 ? uint32_t(m.data2 & 0x7F) << 16 : 0u);
}

std::string midi_device_base_name(const std::string& name) {
  for (const char* prefix : {"MIDIIN", "MIDIOUT"}) {
    const size_t len = std::strlen(prefix);
    if (name.compare(0, len, prefix) != 0) continue;
    size_t i = len;
    while (i < name.size() && name[i] >= '0' && name[i] <= '9') ++i;
    if (i == len || name.compare(i, 2, " (") != 0 || name.back() != ')') continue;
    return name.substr(i + 2, name.size() - i - 3);
  }
  return name;
}

int midi_device_port(const std::string& name) {
  if (midi_device_base_name(name) == name) return 0;
  const size_t digits = name.compare(0, 6, "MIDIIN") == 0 ? 6 : 7;  // MIDIIN or MIDIOUT
  const int n = std::atoi(name.c_str() + digits);
  return n >= 1 && n <= 16 ? n - 1 : 0;
}

void MidiParser::feed(const uint8_t* bytes, size_t n, std::vector<MidiMessage>& out) {
  for (size_t i = 0; i < n; ++i) {
    const uint8_t b = bytes[i];
    if (b >= 0xF8) {  // real-time: may arrive anywhere, even inside another message
      out.push_back(MidiMessage{b, 0, 0});
      continue;
    }
    if (b & 0x80) {
      if (b == 0xF0) {
        sysex_ = true;
        continue;
      }
      if (b == 0xF7) {
        sysex_ = false;
        continue;
      }
      sysex_ = false;
      status_ = b;
      have_ = 0;
      if (data_bytes(b) == 0) {
        out.push_back(MidiMessage{b, 0, 0});
        if (b >= 0xF0) status_ = 0;  // system common: no running status
      }
      continue;
    }
    if (sysex_ || status_ == 0) continue;  // data with nothing to belong to
    data_[have_++] = b;
    if (have_ == data_bytes(status_)) {
      out.push_back(MidiMessage{status_, data_[0], have_ > 1 ? data_[1] : uint8_t(0)});
      have_ = 0;  // running status: the next data bytes reuse status_
      if (status_ >= 0xF0) status_ = 0;
    }
  }
}

}  // namespace twill
