// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/Triforce/JVSIOPassthrough.h"

#include <array>
#include <chrono>
#include <optional>
#include <thread>

#include <fmt/ranges.h>

#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"

#include "Core/Config/MainSettings.h"
#include "Core/HW/Triforce/HostSerialPort.h"

namespace Triforce
{

namespace
{
constexpr u8 JVS_SYNC = 0xE0;
constexpr u8 JVS_MARK = 0xD0;
constexpr int JVS_BAUD = 115200;
// An answer takes about 3 ms; a board that's gone shouldn't stall the game for long.
constexpr auto JVS_TIMEOUT = std::chrono::milliseconds{30};

// The size, on the wire, of the whole frame at the start of `wire` (which starts with SYNC), and
// its destination node; nothing while the frame is incomplete.
struct FrameInfo
{
  std::size_t wire_size;
  u8 node;
  u8 first_command;
};

std::optional<FrameInfo> ParseFrame(std::span<const u8> wire)
{
  // Unescaped: node, count, then count bytes (data + checksum).
  std::size_t pos = 1;
  int unescaped_index = 0;
  u8 node = 0;
  u8 first_command = 0;
  int count = -1;
  while (pos < wire.size())
  {
    u8 value = wire[pos++];
    if (value == JVS_MARK)
    {
      if (pos >= wire.size())
        return std::nullopt;
      value = wire[pos++] + 1;
    }
    if (unescaped_index == 0)
      node = value;
    else if (unescaped_index == 1)
      count = value;
    else if (unescaped_index == 2)
      first_command = value;
    ++unescaped_index;
    if (count >= 0 && unescaped_index == 2 + count)
      return FrameInfo{pos, node, first_command};
  }
  return std::nullopt;
}
}  // namespace

std::unique_ptr<JVSIOPassthrough> JVSIOPassthrough::Create()
{
  const std::string port_name = Config::Get(Config::MAIN_TRIFORCE_JVS_PORT);
  std::string error;
  auto port = HostSerialPort::Open(port_name, JVS_BAUD, &error);
  if (!port)
  {
    PanicAlertFmtT("JVS passthrough: {0}\nThe emulated I/O board is used instead.", error);
    return nullptr;
  }
  NOTICE_LOG_FMT(SERIALINTERFACE_JVSIO, "JVS passthrough: real I/O board on {}", port_name);
  return std::unique_ptr<JVSIOPassthrough>{new JVSIOPassthrough(std::move(port))};
}

JVSIOPassthrough::JVSIOPassthrough(std::unique_ptr<HostSerialPort> port) : m_port{std::move(port)}
{
}

JVSIOPassthrough::~JVSIOPassthrough() = default;

void JVSIOPassthrough::Update()
{
  while (m_port)
  {
    const auto rx_span = GetRxByteSpan();
    if (rx_span.empty())
      return;
    if (rx_span[0] != JVS_SYNC)
    {
      ConsumeRxBytes(1);
      continue;
    }
    const auto frame = ParseFrame(rx_span);
    if (!frame)
      return;  // Wait for the rest of it.

    const auto wire = rx_span.first(frame->wire_size);
    DEBUG_LOG_FMT(SERIALINTERFACE_JVSIO, "JVS passthrough: to board: {:02x}",
                  fmt::join(wire, " "));

    // Drop anything stale (a late answer, an echo) before sending.
    std::array<u8, 64> junk;
    while (m_port->Read(junk) > 0)
    {
    }
    if (m_port->Write(wire) < 0)
    {
      ERROR_LOG_FMT(SERIALINTERFACE_JVSIO, "JVS passthrough: {} lost", m_port->GetName());
      m_port.reset();
      return;
    }

    // A broadcast gets no answer, except Set Address (the board taking it answers).
    const bool answered = frame->node != 0xff || frame->first_command == 0xf1;
    ConsumeRxBytes(frame->wire_size);
    if (answered)
      ReceiveAnswer();
  }
}

void JVSIOPassthrough::ReceiveAnswer()
{
  const auto deadline = std::chrono::steady_clock::now() + JVS_TIMEOUT;
  std::array<u8, 128> buffer;
  m_answer.clear();

  while (std::chrono::steady_clock::now() < deadline)
  {
    const int count = m_port->Read(buffer);
    if (count < 0)
    {
      ERROR_LOG_FMT(SERIALINTERFACE_JVSIO, "JVS passthrough: {} lost", m_port->GetName());
      m_port.reset();
      return;
    }
    if (count == 0)
    {
      std::this_thread::sleep_for(std::chrono::microseconds{200});
      continue;
    }
    for (int i = 0; i != count; ++i)
    {
      const u8 byte_value = buffer[i];
      if (byte_value == JVS_SYNC)
        m_answer.clear();
      else if (m_answer.empty())
        continue;  // Not inside a frame.
      m_answer.push_back(byte_value);

      const auto frame = ParseFrame(m_answer);
      if (!frame)
        continue;
      if (frame->node != 0x00)
      {
        m_answer.clear();  // Our own frame echoed back.
        continue;
      }
      DEBUG_LOG_FMT(SERIALINTERFACE_JVSIO, "JVS passthrough: board: {:02x}",
                    fmt::join(m_answer, " "));
      WriteTxBytes(m_answer);
      m_answer.clear();
      return;
    }
  }
  WARN_LOG_FMT(SERIALINTERFACE_JVSIO, "JVS passthrough: no answer from the board");
}

}  // namespace Triforce
