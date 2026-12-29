// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/HW/Triforce/HostSerialPort.h"

#include <fmt/format.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <glob.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>
#endif

namespace Triforce
{

#ifdef _WIN32

std::unique_ptr<HostSerialPort> HostSerialPort::Open(const std::string& port, int baud,
                                                     std::string* error)
{
  if (port.empty())
  {
    *error = "no port set";
    return nullptr;
  }
  // COM10 and up only open through the device namespace.
  const std::string path = port.starts_with("\\\\.\\") ? port : "\\\\.\\" + port;

  const HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                               OPEN_EXISTING, 0, nullptr);
  if (h == INVALID_HANDLE_VALUE)
  {
    *error = fmt::format("can't open {} (error {})", port, GetLastError());
    return nullptr;
  }

  DCB dcb{};
  dcb.DCBlength = sizeof(dcb);
  if (!GetCommState(h, &dcb))
  {
    *error = fmt::format("{} is not a serial port", port);
    CloseHandle(h);
    return nullptr;
  }
  dcb.BaudRate = static_cast<DWORD>(baud);
  dcb.ByteSize = 8;
  dcb.Parity = NOPARITY;
  dcb.StopBits = ONESTOPBIT;
  dcb.fBinary = TRUE;
  dcb.fParity = FALSE;
  dcb.fOutxCtsFlow = FALSE;
  dcb.fOutxDsrFlow = FALSE;
  dcb.fDsrSensitivity = FALSE;
  dcb.fOutX = FALSE;
  dcb.fInX = FALSE;
  dcb.fNull = FALSE;
  dcb.fAbortOnError = FALSE;
  dcb.fDtrControl = DTR_CONTROL_DISABLE;
  dcb.fRtsControl = RTS_CONTROL_DISABLE;
  if (!SetCommState(h, &dcb))
  {
    *error = fmt::format("{} refused {} baud 8N1", port, baud);
    CloseHandle(h);
    return nullptr;
  }

  // Reads return at once with whatever is there; writes never hang.
  COMMTIMEOUTS timeouts{};
  timeouts.ReadIntervalTimeout = MAXDWORD;
  timeouts.WriteTotalTimeoutConstant = 50;
  SetCommTimeouts(h, &timeouts);
  PurgeComm(h, PURGE_RXCLEAR | PURGE_TXCLEAR);
  EscapeCommFunction(h, CLRRTS);
  EscapeCommFunction(h, CLRDTR);

  std::unique_ptr<HostSerialPort> result{new HostSerialPort};
  result->m_handle = h;
  result->m_name = port;
  return result;
}

std::vector<std::string> HostSerialPort::ListPorts()
{
  std::vector<std::string> ports;
  char target[256];
  for (int i = 1; i <= 64; ++i)
  {
    const std::string name = fmt::format("COM{}", i);
    if (QueryDosDeviceA(name.c_str(), target, sizeof(target)))
      ports.push_back(name);
  }
  return ports;
}

HostSerialPort::~HostSerialPort()
{
  const HANDLE h = static_cast<HANDLE>(m_handle);
  EscapeCommFunction(h, CLRRTS);
  EscapeCommFunction(h, CLRDTR);
  CloseHandle(h);
}

int HostSerialPort::Read(std::span<u8> bytes)
{
  DWORD got = 0;
  if (!ReadFile(static_cast<HANDLE>(m_handle), bytes.data(), static_cast<DWORD>(bytes.size()),
                &got, nullptr))
  {
    return -1;
  }
  return static_cast<int>(got);
}

int HostSerialPort::Write(std::span<const u8> bytes)
{
  DWORD put = 0;
  if (!WriteFile(static_cast<HANDLE>(m_handle), bytes.data(), static_cast<DWORD>(bytes.size()),
                 &put, nullptr))
  {
    return -1;
  }
  return static_cast<int>(put);
}

void HostSerialPort::SetRTS(bool on)
{
  EscapeCommFunction(static_cast<HANDLE>(m_handle), on ? SETRTS : CLRRTS);
}

void HostSerialPort::SetDTR(bool on)
{
  EscapeCommFunction(static_cast<HANDLE>(m_handle), on ? SETDTR : CLRDTR);
}

#else  // POSIX

static speed_t BaudConstant(int baud)
{
  switch (baud)
  {
  case 4800:
    return B4800;
  case 9600:
    return B9600;
  case 19200:
    return B19200;
  case 38400:
    return B38400;
  case 57600:
    return B57600;
  case 115200:
    return B115200;
  default:
    return 0;
  }
}

std::unique_ptr<HostSerialPort> HostSerialPort::Open(const std::string& port, int baud,
                                                     std::string* error)
{
  if (port.empty())
  {
    *error = "no port set";
    return nullptr;
  }
  const speed_t speed = BaudConstant(baud);
  if (speed == 0)
  {
    *error = fmt::format("unsupported baud rate {}", baud);
    return nullptr;
  }
  const int fd = open(port.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
  if (fd < 0)
  {
    *error = fmt::format("can't open {}: {}", port, std::strerror(errno));
    return nullptr;
  }
  termios t{};
  if (tcgetattr(fd, &t) < 0)
  {
    *error = fmt::format("{} is not a serial port", port);
    close(fd);
    return nullptr;
  }
  cfmakeraw(&t);
  t.c_cflag &= ~(CSTOPB | PARENB | CSIZE | CRTSCTS);
  t.c_cflag |= CS8 | CLOCAL | CREAD;
  t.c_cc[VMIN] = 0;
  t.c_cc[VTIME] = 0;
  cfsetispeed(&t, speed);
  cfsetospeed(&t, speed);
  if (tcsetattr(fd, TCSANOW, &t) < 0)
  {
    *error = fmt::format("{} refused {} baud 8N1", port, baud);
    close(fd);
    return nullptr;
  }
  tcflush(fd, TCIOFLUSH);
  int bits = TIOCM_RTS | TIOCM_DTR;
  ioctl(fd, TIOCMBIC, &bits);

  std::unique_ptr<HostSerialPort> result{new HostSerialPort};
  result->m_fd = fd;
  result->m_name = port;
  return result;
}

std::vector<std::string> HostSerialPort::ListPorts()
{
  std::vector<std::string> ports;
  for (const char* pattern :
       {"/dev/ttyUSB*", "/dev/ttyACM*", "/dev/cu.usbserial*", "/dev/ttyS*"})
  {
    glob_t g;
    if (glob(pattern, 0, nullptr, &g) != 0)
      continue;
    for (std::size_t i = 0; i < g.gl_pathc; ++i)
      ports.emplace_back(g.gl_pathv[i]);
    globfree(&g);
  }
  return ports;
}

HostSerialPort::~HostSerialPort()
{
  int bits = TIOCM_RTS | TIOCM_DTR;
  ioctl(m_fd, TIOCMBIC, &bits);
  close(m_fd);
}

int HostSerialPort::Read(std::span<u8> bytes)
{
  const ssize_t n = read(m_fd, bytes.data(), bytes.size());
  if (n < 0)
    return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
  return static_cast<int>(n);
}

int HostSerialPort::Write(std::span<const u8> bytes)
{
  const ssize_t n = write(m_fd, bytes.data(), bytes.size());
  if (n < 0)
    return (errno == EAGAIN || errno == EINTR) ? 0 : -1;
  return static_cast<int>(n);
}

void HostSerialPort::SetRTS(bool on)
{
  int bit = TIOCM_RTS;
  ioctl(m_fd, on ? TIOCMBIS : TIOCMBIC, &bit);
}

void HostSerialPort::SetDTR(bool on)
{
  int bit = TIOCM_DTR;
  ioctl(m_fd, on ? TIOCMBIS : TIOCMBIC, &bit);
}

#endif

}  // namespace Triforce
