// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/Triforce/MarioKartGP.h"

#include <array>

#include <fmt/ranges.h>

#include "Common/BitUtils.h"
#include "Common/ChunkFile.h"
#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"
#include "Common/Swap.h"

#include "Core/Config/MainSettings.h"
#include "Core/HW/Triforce/HostSerialPort.h"

#include "Core/HW/GCPad.h"

#include "InputCommon/GCPadStatus.h"

namespace
{
constexpr std::array<u8, 3> ACK_NO_ERROR{'E', '0', '0'};
constexpr std::array<u8, 3> ACK_POWER_ON{'C', '0', '1'};
constexpr std::array<u8, 3> ACK_POWER_OFF{'C', '0', '6'};
}  // namespace

namespace Triforce
{

void MarioKartGPCommon_IOAdapter::Update()
{
  auto* const io_ports = GetIOPorts();

  // TODO: Devices (e.g. Camera, Networking) can be disabled but it's not yet fully figured out.
  constexpr u8 DISABLE_DEVICES = 0xff;
  io_ports->GetStatusSwitches()[0] &= DISABLE_DEVICES;

  const GCPadStatus pad_status = Pad::GetStatus(0);

  const auto switch_inputs = io_ports->GetSwitchInputs(0);
  // Start
  if (pad_status.button & PAD_BUTTON_START)
    switch_inputs[0] |= 0x80;

  // Item button
  if (pad_status.button & PAD_BUTTON_A)
    switch_inputs[1] |= 0x20;
  // VS-Cancel button
  if (pad_status.button & PAD_BUTTON_B)
    switch_inputs[1] |= 0x02;

  const auto analog_inputs = io_ports->GetAnalogInputs();
  // Steering
  analog_inputs[0] = Common::ExpandValue<u16>(pad_status.stickX, 8);
  // Gas
  analog_inputs[1] = Common::ExpandValue<u16>(pad_status.triggerRight, 8);
  // Brake
  analog_inputs[2] = Common::ExpandValue<u16>(pad_status.triggerLeft, 8);
}

void MarioKartGPCommon_IOAdapter::HandleGenericOutputsChanged(std::span<const u8> bits_set,
                                                              std::span<const u8> bits_cleared)
{
  if (bits_set[0] & 0x80u)
    m_steering_wheel->Reset();

  // The motor's POWER line, for a real steering board.
  if (bits_set[0] & 0x80u)
    m_steering_wheel->SetPower(true);
  else if (bits_cleared[0] & 0x80u)
    m_steering_wheel->SetPower(false);

  const u8 bits_changed_0 = bits_set[0] | bits_cleared[0];

  constexpr auto LED_NAMES = std::to_array<std::pair<u8, const char*>>({
      {0x04, "ITEM BUTTON"},
      {0x08, "CANCEL BUTTON"},
  });

  for (const auto& [led_value, led_name] : LED_NAMES)
  {
    if (bits_changed_0 & led_value)
    {
      INFO_LOG_FMT(SERIALINTERFACE_JVSIO, "JVS-IO: {}: {}", led_name,
                   (bits_set[0] & led_value) ? "ON" : "OFF");
    }
  }
}

MarioKartGPSteeringWheel::MarioKartGPSteeringWheel()
{
  if (!Config::Get(Config::MAIN_TRIFORCE_STEERING_PASSTHROUGH))
    return;

  const std::string port_name = Config::Get(Config::MAIN_TRIFORCE_STEERING_PORT);
  const int baud = Config::Get(Config::MAIN_TRIFORCE_STEERING_BAUD);
  m_power_line = Config::Get(Config::MAIN_TRIFORCE_STEERING_POWER_LINE);
  m_power_invert = Config::Get(Config::MAIN_TRIFORCE_STEERING_POWER_INVERT);

  std::string error;
  m_port = HostSerialPort::Open(port_name, baud, &error);
  if (!m_port)
  {
    PanicAlertFmtT("Steering board passthrough: {0}\nThe emulated steering wheel is used instead.",
                   error);
    return;
  }
  NOTICE_LOG_FMT(SERIALINTERFACE_AMBB, "SteeringWheel: real board on {}, {} baud, POWER on {}",
                 port_name, baud,
                 m_power_line == 1 ? "RTS" : m_power_line == 2 ? "DTR" : "nothing");
  ApplyPower();
}

MarioKartGPSteeringWheel::~MarioKartGPSteeringWheel() = default;

void MarioKartGPSteeringWheel::SetPower(bool on)
{
  m_power = on;
  if (m_port)
  {
    INFO_LOG_FMT(SERIALINTERFACE_AMBB, "SteeringWheel: POWER {}", on ? "on" : "off");
    ApplyPower();
  }
}

void MarioKartGPSteeringWheel::ApplyPower()
{
  const bool level = m_power != m_power_invert;
  if (m_power_line == 1)
    m_port->SetRTS(level);
  else if (m_power_line == 2)
    m_port->SetDTR(level);
}

void MarioKartGPSteeringWheel::UpdatePassthrough()
{
  // The game's bytes go to the board as they come.
  const auto rx_span = GetRxByteSpan();
  if (!rx_span.empty())
  {
    DEBUG_LOG_FMT(SERIALINTERFACE_AMBB, "SteeringWheel: to board: {:02x}",
                  fmt::join(rx_span, " "));
    if (m_port->Write(rx_span) < 0)
    {
      ERROR_LOG_FMT(SERIALINTERFACE_AMBB, "SteeringWheel: {} lost", m_port->GetName());
      m_port.reset();
      return;
    }
    ConsumeRxBytes(rx_span.size());
  }

  std::array<u8, 64> buffer;
  const int count = m_port->Read(buffer);
  if (count < 0)
  {
    ERROR_LOG_FMT(SERIALINTERFACE_AMBB, "SteeringWheel: {} lost", m_port->GetName());
    m_port.reset();
    return;
  }
  m_from_board.insert(m_from_board.end(), buffer.begin(), buffer.begin() + count);

  // The board's answers are whole 3-byte messages: 'H' and a position (0-0x3FF), or a status
  // such as "E00", "C01", "C06". Only whole messages go to the game; anything else (the debug
  // text of SW2-3, a glitch) is skipped a byte at a time.
  std::size_t pos = 0;
  while (m_from_board.size() - pos >= 3)
  {
    const u8 a = m_from_board[pos];
    const u8 b = m_from_board[pos + 1];
    const u8 c = m_from_board[pos + 2];
    const bool is_position = a == 'H' && b <= 0x03;
    const bool is_status = (a == 'C' || a == 'E') && b >= '0' && b <= '9' && c >= '0' && c <= '9';
    if (is_position || is_status)
    {
      if (is_status)
        INFO_LOG_FMT(SERIALINTERFACE_AMBB, "SteeringWheel: board says {:c}{:c}{:c}", a, b, c);
      WriteTxBytes(std::span{m_from_board}.subspan(pos, 3));
      pos += 3;
    }
    else
    {
      ++pos;
    }
  }
  m_from_board.erase(m_from_board.begin(), m_from_board.begin() + pos);
}

void MarioKartGPSteeringWheel::Update()
{
  if (m_port)
  {
    UpdatePassthrough();
    return;
  }

  constexpr std::size_t REQUEST_SIZE = 10;

  std::size_t rx_position = 0;
  while (true)
  {
    const auto rx_span = GetRxByteSpan().subspan(rx_position);

    if (rx_span.size() < REQUEST_SIZE)
      break;  // Wait for more data.

    ProcessRequest(rx_span.first<REQUEST_SIZE>());
    rx_position += REQUEST_SIZE;
  }

  ConsumeRxBytes(rx_position);
}

void MarioKartGPSteeringWheel::ProcessRequest(std::span<const u8> request)
{
  DEBUG_LOG_FMT(SERIALINTERFACE_AMBB, "SteeringWheel: Request: {:02x}", fmt::join(request, " "));

  const u32 cmd = Common::swap32(request.data());
  if (cmd != 0xffffff01)
  {
    WARN_LOG_FMT(SERIALINTERFACE_AMBB, "SteeringWheel: Unknown command: {:08x}", cmd);
    return;
  }

  const u16 centering_force = Common::swap16(request.data() + 4);
  const u16 friction_force = Common::swap16(request.data() + 6);
  const u16 roll = Common::swap16(request.data() + 8);

  DEBUG_LOG_FMT(SERIALINTERFACE_AMBB, "SteeringWheel: FFB: {:04x} {:04x} {:04x}", centering_force,
                friction_force, roll);

  switch (m_init_state)
  {
  case 0:
    // The game seems to expect this on power up.
    WriteTxBytes(ACK_NO_ERROR);
    ++m_init_state;
    break;

  default:
    // The game won't send non-zero forces unless the "POWER_ON" response is observed.
    // After a race, the game gradually lowers the force to 0 and expects a "POWER_OFF" response.
    // The meaning of these responses is not really understood.
    // Cycling between "POWER_OFF" and "POWER_ON" seems to make the game happy for now..

    if (m_init_state == 1)
    {
      WriteTxBytes(ACK_POWER_OFF);
      ++m_init_state;
    }
    else
    {
      WriteTxBytes(ACK_POWER_ON);
      m_init_state = 1;
    }
    break;
  }
}

void MarioKartGPSteeringWheel::Reset()
{
  INFO_LOG_FMT(SERIALINTERFACE_AMBB, "SteeringWheel: Reset");
  m_init_state = 0;
}

void MarioKartGPSteeringWheel::DoState(PointerWrap& p)
{
  p.Do(m_init_state);
}

}  // namespace Triforce
