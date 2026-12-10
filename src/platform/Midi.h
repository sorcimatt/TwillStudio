// MIDI (design §8): the message type, a byte-stream parser, and the port interface platforms
// implement.
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace twill {

struct MidiMessage {
  uint8_t status = 0, data1 = 0, data2 = 0;
  int32_t source = -1;  // received: which device it came from (an id the port chooses); -1 unknown
  int64_t time_us = 0;  // received: when, on the steady clock (MidiSender::now_us()); 0 unknown
  // Received: which of the device's ports (0: its first). Some keyboards send each knob on two
  // ports at once, with different numbers (the Oxygen Pro: its own port and its DAW port).
  uint8_t port = 0;
  uint8_t type() const { return status & 0xF0; }
  int channel() const { return status & 0x0F; }
  bool is_note_on() const { return type() == 0x90 && data2 > 0; }
  bool is_note_off() const { return type() == 0x80 || (type() == 0x90 && data2 == 0); }
  int size() const;  // bytes on the wire: 1, 2 or 3
};

// Turns a byte stream into messages: running status, real-time bytes in the middle of messages,
// and system exclusive (skipped).
class MidiParser {
 public:
  // Appends complete messages to `out`.
  void feed(const uint8_t* bytes, size_t n, std::vector<MidiMessage>& out);

 private:
  uint8_t status_ = 0;
  uint8_t data_[2] = {};
  int have_ = 0;
  bool sysex_ = false;
};

// A short message packed in one 32-bit word, as Windows' MIDI API (WinMM) hands it over and takes
// it: the status in the low byte, then the data bytes. Unpacking gives false for what isn't a whole
// short message (no status byte, or the start of system exclusive); data bytes past the message's
// size are cleared, so a program change doesn't carry a stray second byte.
bool unpack_short_midi(uint32_t packed, MidiMessage& out);
uint32_t pack_short_midi(const MidiMessage& m);
// A device's name without the "MIDIIN2 (" ... ")" or "MIDIOUT3 (" ... ")" Windows puts round the second
// and later ports of one device, so all of a device's ports (and its input and output) share a name.
std::string midi_device_base_name(const std::string& name);
// Which of a device's ports a Windows port name is, 0-based: "MIDIIN3 (Oxygen Pro Mini)" 2, the
// device's own name 0.
int midi_device_port(const std::string& name);

// Every connected device, merged: messages from all inputs, sends to all outputs.
class MidiPort {
 public:
  virtual ~MidiPort() = default;
  virtual void poll(std::vector<MidiMessage>& in) = 0;  // everything received since the last call
  virtual void send(const MidiMessage& m) = 0;
  // To every device but the one `source` names, so a note played on a synth's own keys isn't
  // sent back to it (it plays those itself, and one that echoes its input would loop).
  virtual void send_except(const MidiMessage& m, int32_t source) {
    (void)source;
    send(m);
  }
  virtual std::string describe() const = 0;             // e.g. "2 inputs, 1 output"
};

}  // namespace twill
