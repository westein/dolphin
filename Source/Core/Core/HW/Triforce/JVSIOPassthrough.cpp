// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/Triforce/JVSIOPassthrough.h"

#include <array>
#include <chrono>
#include <algorithm>
#include <optional>
#include <string>
#include <thread>

#include <fmt/ranges.h>

#include "Common/Logging/Log.h"
#include "Common/MsgHandler.h"

#include "Core/Config/MainSettings.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/Triforce/HostSerialPort.h"
#include "Core/Host.h"
#include "VideoCommon/OnScreenDisplay.h"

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

std::vector<u8> Unescape(std::span<const u8> wire)
{
  std::vector<u8> result;
  bool escaped = false;
  for (std::size_t i = 1; i < wire.size(); ++i)
  {
    if (wire[i] == JVS_MARK && !escaped)
    {
      escaped = true;
      continue;
    }
    result.push_back(escaped ? u8(wire[i] + 1) : wire[i]);
    escaped = false;
  }
  return result;  // node, count, data..., checksum
}

// The bytes a command's answer carries after its report byte, and the argument bytes it takes,
// for the commands games mix with the switch poll; nothing for anything else.
std::optional<std::pair<int, int>> CommandSizes(std::span<const u8> request)
{
  const auto arg = [&](std::size_t i) { return i < request.size() ? int(request[i]) : -1; };
  switch (request[0])
  {
  case 0x11:
  case 0x12:
  case 0x13:
    return std::pair{1, 0};
  case 0x20:
    return arg(2) < 0 ? std::nullopt : std::optional{std::pair{1 + arg(1) * arg(2), 2}};
  case 0x21:
  case 0x22:
  case 0x23:
    return arg(1) < 0 ? std::nullopt : std::optional{std::pair{2 * arg(1), 1}};
  case 0x25:
    return std::pair{4, 1};
  case 0x30:
  case 0x31:
    return std::pair{0, 3};
  case 0x32:
    return arg(1) < 0 ? std::nullopt : std::optional{std::pair{0, 1 + arg(1)}};
  case 0x33:
    return arg(1) < 0 ? std::nullopt : std::optional{std::pair{0, 1 + 2 * arg(1)}};
  case 0x37:
  case 0x38:
    return std::pair{0, 2};
  default:
    return std::nullopt;
  }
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

JVSIOPassthrough::JVSIOPassthrough(std::unique_ptr<HostSerialPort> port)
    : m_port{std::move(port)}, m_exit_combo{Config::Get(Config::MAIN_TRIFORCE_JVS_EXIT_COMBO)}
{
  ParseRemap(Config::Get(Config::MAIN_TRIFORCE_JVS_REMAP));
}

std::optional<JVSIOPassthrough::Switch> JVSIOPassthrough::ParseSwitch(std::string_view text)
{
  std::vector<int> numbers;
  bool system = false;
  std::size_t i = 0;
  if (text.starts_with("sys."))
  {
    system = true;
    i = 4;
  }
  else if (text.starts_with("p"))
  {
    i = 1;
  }
  else
  {
    return std::nullopt;
  }
  int value = -1;
  for (; i <= text.size(); ++i)
  {
    if (i < text.size() && text[i] >= '0' && text[i] <= '9')
    {
      value = (value < 0 ? 0 : value * 10) + (text[i] - '0');
      if (value > 99)
        return std::nullopt;
    }
    else if (i == text.size() || text[i] == '.')
    {
      if (value < 0)
        return std::nullopt;
      numbers.push_back(value);
      value = -1;
    }
    else
    {
      return std::nullopt;
    }
  }
  if (system && numbers.size() == 1 && numbers[0] <= 7)
    return Switch{0, 0, numbers[0]};
  if (!system && numbers.size() == 3 && numbers[0] >= 1 && numbers[2] <= 7)
    return Switch{numbers[0], numbers[1], numbers[2]};
  return std::nullopt;
}

void JVSIOPassthrough::ParseRemap(std::string_view text)
{
  std::string entry;
  const auto finish = [&] {
    if (entry.empty())
      return;
    const std::size_t arrow = entry.find('>');
    std::optional<Switch> to;
    if (arrow != std::string::npos)
      to = ParseSwitch(std::string_view{entry}.substr(arrow + 1));
    const std::string_view from_text = std::string_view{entry}.substr(0, arrow);
    const std::optional<Switch> from = ParseSwitch(from_text);
    if (!to || (!from && from_text != "off"))
    {
      PanicAlertFmtT("JVS passthrough: can't read button remap entry \"{0}\"; it's skipped.",
                     entry);
    }
    else
    {
      m_remap.emplace_back(from, *to);
      NOTICE_LOG_FMT(SERIALINTERFACE_JVSIO, "JVS passthrough: remap {}", entry);
    }
    entry.clear();
  };
  for (const char c : text)
  {
    if (c == ',' || c == ';')
      finish();
    else if (c != ' ' && c != '\t')
      entry.push_back(char(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c));
  }
  finish();
}

void JVSIOPassthrough::ApplyRemap(std::vector<u8>& answer_wire)
{
  // Without SegaBoot the game's test menu crashes (as the emulated board's Test button knows):
  // hold the cabinet's Test switch back then.
  auto remap = m_remap;
  if (!AMMediaboard::GetTestMenu())
  {
    remap.emplace_back(std::nullopt, Switch{0, 0, 7});
    if (!m_told_no_segaboot && m_request.size() >= 4)
    {
      const std::vector<u8> raw = Unescape(answer_wire);
      // The system byte follows the status and the switch command's report byte.
      if (m_request[2] == 0x20 && raw.size() > 5 && raw[2] == 0x01 && (raw[4] & 0x80))
      {
        m_told_no_segaboot = true;
        OSD::AddMessage("Test menu is disabled due to missing SegaBoot.", OSD::Duration::NORMAL,
                        OSD::Color::RED);
      }
    }
  }
  if (remap.empty() || m_request.size() < 4)
    return;
  std::vector<u8> answer = Unescape(answer_wire);  // node, count, status, reports..., sum
  if (answer.size() < 5 || answer[2] != 0x01)
    return;

  std::size_t a = 3;
  std::size_t q = 2;
  const std::size_t request_end = m_request.size() - 1;
  while (q < request_end && a + 1 < answer.size())
  {
    const auto sizes = CommandSizes(std::span{m_request}.subspan(q, request_end - q));
    if (!sizes || answer[a] != 0x01)
      return;
    if (m_request[q] == 0x20)
    {
      const int players = m_request[q + 1];
      const int bytes = m_request[q + 2];
      if (a + 1 + sizes->first >= answer.size())
        return;
      u8* const data = &answer[a + 1];  // system byte, then each player's bytes
      const auto offset = [&](const Switch& s) -> int {
        if (s.player == 0)
          return 0;
        if (s.player > players || s.byte >= bytes)
          return -1;
        return 1 + (s.player - 1) * bytes + s.byte;
      };
      const std::vector<u8> original(data, data + sizes->first);
      // Clear every destination, then OR in its sources as the board read them.
      for (const auto& [from, to] : remap)
      {
        if (const int o = offset(to); o >= 0)
          data[o] &= u8(~(1u << to.bit));
      }
      for (const auto& [from, to] : remap)
      {
        const int o = offset(to);
        const int f = from ? offset(*from) : -1;
        if (o >= 0 && f >= 0 && (original[f] & (1u << from->bit)))
          data[o] |= u8(1u << to.bit);
      }
      if (std::equal(original.begin(), original.end(), data))
        return;

      u8 sum = 0;
      for (std::size_t i = 0; i + 1 < answer.size(); ++i)
        sum += answer[i];
      answer.back() = sum;
      answer_wire.assign(1, JVS_SYNC);
      for (const u8 value : answer)
      {
        if (value == JVS_SYNC || value == JVS_MARK)
        {
          answer_wire.push_back(JVS_MARK);
          answer_wire.push_back(u8(value - 1));
        }
        else
        {
          answer_wire.push_back(value);
        }
      }
      return;
    }
    a += 1 + sizes->first;
    q += 1 + sizes->second;
  }
}

void JVSIOPassthrough::WatchSwitches(std::span<const u8> answer_wire)
{
  if (!m_exit_combo || m_exit_requested || m_request.size() < 4)
    return;
  const std::vector<u8> answer = Unescape(answer_wire);
  // answer: node, count, status, then each command's report and data.
  if (answer.size() < 4 || answer[2] != 0x01)
    return;

  std::size_t a = 3;
  std::size_t q = 2;  // m_request: node, count, commands..., checksum
  const std::size_t request_end = m_request.size() - 1;
  while (q < request_end && a + 1 < answer.size())
  {
    const auto sizes = CommandSizes(std::span{m_request}.subspan(q, request_end - q));
    if (!sizes || answer[a] != 0x01)
      return;
    if (m_request[q] == 0x20)
    {
      if (sizes->first < 3 || a + 3 >= answer.size())
        return;
      // View Change + Mode Change: player 1's second switch byte, bits 1 and 0 (where a Namco
      // FCA reports the two cabinet buttons).
      const bool held = (answer[a + 3] & 0x03) == 0x03;
      const auto now = std::chrono::steady_clock::now();
      if (!held)
        m_combo_since.reset();
      else if (!m_combo_since)
        m_combo_since = now;
      else if (now - *m_combo_since >= std::chrono::seconds{3})
      {
        NOTICE_LOG_FMT(SERIALINTERFACE_JVSIO, "JVS passthrough: View + Mode held: stopping");
        m_exit_requested = true;
        Host_Message(HostMessageID::WMUserStop);
      }
      return;
    }
    a += 1 + sizes->first;
    q += 1 + sizes->second;
  }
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
    m_request = Unescape(wire);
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
      WatchSwitches(m_answer);  // the cabinet's own buttons, before any remap
      ApplyRemap(m_answer);
      WriteTxBytes(m_answer);
      m_answer.clear();
      return;
    }
  }
  WARN_LOG_FMT(SERIALINTERFACE_JVSIO, "JVS passthrough: no answer from the board");
}

}  // namespace Triforce
