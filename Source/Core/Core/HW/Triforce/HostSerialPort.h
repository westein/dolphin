// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <memory>
#include <span>
#include <string>
#include <vector>

#include "Common/CommonTypes.h"

namespace Triforce
{

// A serial port of the host, for a real cabinet board (8N1, no flow control).
// Reads and writes never block.
class HostSerialPort
{
public:
  // "COM11" on Windows, "/dev/ttyUSB0" elsewhere. nullptr on failure, with the reason in error.
  static std::unique_ptr<HostSerialPort> Open(const std::string& port, int baud,
                                              std::string* error);

  // The serial ports this host has now ("COM3", "/dev/ttyUSB0"...), for the settings page.
  static std::vector<std::string> ListPorts();

  ~HostSerialPort();

  HostSerialPort(const HostSerialPort&) = delete;
  HostSerialPort& operator=(const HostSerialPort&) = delete;

  // Whatever has arrived, up to bytes.size(); -1 when the port was lost.
  int Read(std::span<u8> bytes);
  // -1 when the port was lost.
  int Write(std::span<const u8> bytes);

  // The modem control lines: asserted = positive RS-232 voltage.
  void SetRTS(bool on);
  void SetDTR(bool on);

  const std::string& GetName() const { return m_name; }

private:
  HostSerialPort() = default;

#ifdef _WIN32
  void* m_handle = nullptr;
#else
  int m_fd = -1;
#endif
  std::string m_name;
};

}  // namespace Triforce
