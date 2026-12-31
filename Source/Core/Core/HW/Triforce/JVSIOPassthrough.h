// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <span>
#include <vector>

#include "Common/CommonTypes.h"

#include "Core/HW/Triforce/SerialDevice.h"

namespace Triforce
{
class HostSerialPort;

// The cabinet's own JVS I/O board (Namco FCA, Sega 837-xxxx...) on a USB-RS485 adapter, in place
// of an emulated one (MAIN_TRIFORCE_JVS_PASSTHROUGH). The game's JVS frames go to the board at
// 115200 baud, as they are on the wire, and its answers come back. The game then reads the real
// controls and drives the real lamps and outputs (on a Namco FCA, the steering board's POWER too).
class JVSIOPassthrough final : public SerialDevice
{
public:
  // nullptr (after telling the user) when the port can't be opened.
  static std::unique_ptr<JVSIOPassthrough> Create();

  ~JVSIOPassthrough() override;

  void Update() override;

private:
  explicit JVSIOPassthrough(std::unique_ptr<HostSerialPort> port);

  // Waits (briefly) for the board's answer to the frame just sent.
  void ReceiveAnswer();

  // View Change + Mode Change held for 3 s on the cabinet stops the game (and, started with -b,
  // quits Dolphin), so a frontend driven by the cabinet's controls can take over.
  void WatchSwitches(std::span<const u8> answer_wire);

  std::unique_ptr<HostSerialPort> m_port;
  std::vector<u8> m_answer;
  std::vector<u8> m_request;  // The frame being answered, unescaped.
  bool m_exit_combo = false;
  bool m_exit_requested = false;
  std::optional<std::chrono::steady_clock::time_point> m_combo_since;
};

}  // namespace Triforce
