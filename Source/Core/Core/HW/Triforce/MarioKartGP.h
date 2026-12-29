// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <vector>

#include "Core/HW/Triforce/IOPorts.h"
#include "Core/HW/Triforce/SerialDevice.h"

namespace Triforce
{

class HostSerialPort;

// FFB wheel used by MarioKartGP and MarioKartGP2.
// With MAIN_TRIFORCE_STEERING_PASSTHROUGH set, a real Namco STR PCB on a host serial port takes
// the place of the emulated one: the game's frames go out to it, its answers come back, and the
// game's POWER output (JVS output bit 0x80, the board's FREE input) is driven on the port's RTS
// or DTR line through an optocoupler.
class MarioKartGPSteeringWheel final : public SerialDevice
{
public:
  MarioKartGPSteeringWheel();
  ~MarioKartGPSteeringWheel() override;

  void Update() override;

  void Reset();

  // The JVS output that powers the wheel motor.
  void SetPower(bool on);

  void DoState(PointerWrap&) override;

private:
  void ProcessRequest(std::span<const u8>);

  void UpdatePassthrough();
  void ApplyPower();

  u8 m_init_state = 0;

  std::unique_ptr<HostSerialPort> m_port;
  int m_power_line = 0;
  bool m_power_invert = false;
  bool m_power = false;
  std::vector<u8> m_from_board;
};

// Used for both MarioKartGP and MarioKartGP2.
class MarioKartGPCommon_IOAdapter final : public IOAdapter
{
public:
  explicit MarioKartGPCommon_IOAdapter(MarioKartGPSteeringWheel* steering_wheel)
      : m_steering_wheel{steering_wheel}
  {
  }

  void Update() override;

protected:
  void HandleGenericOutputsChanged(std::span<const u8> bits_set,
                                   std::span<const u8> bits_cleared) override;

private:
  MarioKartGPSteeringWheel* const m_steering_wheel;
};

}  // namespace Triforce
