// Copyright 2026 Dolphin Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "DolphinQt/Settings/TriforcePane.h"

#include <QComboBox>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QHeaderView>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTableWidget>
#include <QVBoxLayout>

#include <fmt/format.h>
#include <fmt/ranges.h>

#include "Common/Logging/Log.h"

#include "Core/Config/MainSettings.h"
#include "Core/HW/DVD/AMMediaboard.h"
#include "Core/HW/Triforce/HostSerialPort.h"

#include "DolphinQt/Config/ConfigControls/ConfigBool.h"
#include "DolphinQt/Config/ConfigControls/ConfigChoice.h"
#include "DolphinQt/Config/Mapping/MappingWindow.h"
#include "DolphinQt/QtUtils/NonDefaultQPushButton.h"
#include "DolphinQt/QtUtils/QtUtils.h"

namespace
{

constexpr int COLUMN_EMULATED = 0;
constexpr int COLUMN_REAL = 1;
constexpr int COLUMN_DESCRIPTION = 2;

class IPRedirectionsDialog final : public QDialog
{
public:
  explicit IPRedirectionsDialog(QWidget* parent);

private:
  void LoadConfig();
  void SaveConfig() const;

  void LoadDefault();
  void OnClear();

  QTableWidget* m_ip_redirections_table;
};

// A serial port setting: an editable list of the ports this machine has now (refreshed by the
// button), so another name (COM40, /dev/serial/by-id/...) can also be typed in.
QWidget* CreateSerialPortPicker(const Config::Info<std::string>& setting)
{
  auto* const widget = new QWidget;
  auto* const layout = new QHBoxLayout{widget};
  layout->setContentsMargins(0, 0, 0, 0);

  auto* const combo = new QComboBox;
  combo->setEditable(true);
  combo->setInsertPolicy(QComboBox::NoInsert);
  combo->setMinimumContentsLength(12);
  auto* const refresh = new QPushButton{QObject::tr("Refresh")};
  layout->addWidget(combo, 1);
  layout->addWidget(refresh);

  const auto fill = [combo, setting] {
    const QSignalBlocker blocker{combo};
    combo->clear();
    for (const std::string& name : Triforce::HostSerialPort::ListPorts())
      combo->addItem(QString::fromStdString(name));
    combo->setCurrentText(QString::fromStdString(Config::Get(setting)));
  };
  fill();

  QObject::connect(refresh, &QPushButton::clicked, combo, fill);
  QObject::connect(combo, &QComboBox::currentTextChanged, combo, [setting](const QString& text) {
    Config::SetBaseOrCurrent(setting, text.trimmed().toStdString());
  });
  return widget;
}

}  // namespace

TriforcePane::TriforcePane()
{
  auto* const main_layout = new QVBoxLayout{this};

  auto* const controllers_group = new QGroupBox{tr("Controllers")};
  main_layout->addWidget(controllers_group);

  auto* const controllers_layout = new QVBoxLayout{controllers_group};

  auto* const configure_controllers_button = new NonDefaultQPushButton{tr("Configure")};
  controllers_layout->addWidget(configure_controllers_button);

  connect(configure_controllers_button, &QPushButton::clicked, this, [this] {
    auto* const window = new MappingWindow(this, MappingWindow::Type::MAPPING_AM_BASEBOARD, 0);
    window->setAttribute(Qt::WA_DeleteOnClose, true);
    window->setWindowModality(Qt::WindowModality::WindowModal);
    window->show();
  });

  auto* const ip_redirection_group = new QGroupBox{tr("IP Address Redirections")};
  main_layout->addWidget(ip_redirection_group);

  auto* const ip_redirection_layout = new QVBoxLayout{ip_redirection_group};

  auto* const configure_ip_redirections_button = new NonDefaultQPushButton{tr("Configure")};
  ip_redirection_layout->addWidget(configure_ip_redirections_button);

  connect(configure_ip_redirections_button, &QPushButton::clicked, this, [this] {
    auto* const ip_redirections = new IPRedirectionsDialog{this};
    ip_redirections->setAttribute(Qt::WA_DeleteOnClose);
    ip_redirections->open();
  });

  // A real Namco STR steering board on a host serial port (Mario Kart Arcade GP 1/2).
  auto* const steering_group = new QGroupBox{tr("Real Steering Board (Mario Kart GP)")};
  main_layout->addWidget(steering_group);

  auto* const steering_layout = new QFormLayout{steering_group};

  steering_layout->addRow(new ConfigBool{tr("Use real STR board on a serial port"),
                                         Config::MAIN_TRIFORCE_STEERING_PASSTHROUGH});

  steering_layout->addRow(tr("Serial port:"),
                          CreateSerialPortPicker(Config::MAIN_TRIFORCE_STEERING_PORT));

  steering_layout->addRow(tr("Baud rate:"),
                          new ConfigChoiceMap<int>{{{QStringLiteral("9600"), 9600},
                                                    {QStringLiteral("19200"), 19200},
                                                    {QStringLiteral("38400"), 38400}},
                                                   Config::MAIN_TRIFORCE_STEERING_BAUD});

  steering_layout->addRow(
      tr("POWER line:"),
      new ConfigChoice{{tr("None"), tr("RTS"), tr("DTR")}, Config::MAIN_TRIFORCE_STEERING_POWER_LINE});

  steering_layout->addRow(new ConfigBool{tr("Invert POWER line (asserted = motor off)"),
                                         Config::MAIN_TRIFORCE_STEERING_POWER_INVERT});

  auto* const steering_note = new QLabel{
      tr("The baud rate must match the board's SW2-4 (ON: 9600, OFF: 19200). Keep SW2-3 OFF. "
         "The POWER line drives the board's FREE input through an optocoupler. "
         "Takes effect when a game starts.")};
  steering_note->setWordWrap(true);
  steering_layout->addRow(steering_note);

  // The cabinet's real JVS I/O board on a USB-RS485 adapter (any Triforce game).
  auto* const jvs_group = new QGroupBox{tr("Real I/O Board (JVS)")};
  main_layout->addWidget(jvs_group);

  auto* const jvs_layout = new QFormLayout{jvs_group};
  jvs_layout->addRow(new ConfigBool{tr("Use the cabinet's JVS I/O board on a serial port"),
                                    Config::MAIN_TRIFORCE_JVS_PASSTHROUGH});
  jvs_layout->addRow(tr("RS-485 port:"), CreateSerialPortPicker(Config::MAIN_TRIFORCE_JVS_PORT));
  jvs_layout->addRow(new ConfigBool{tr("Hold View Change + Mode Change for 3 seconds to stop the game"),
                                    Config::MAIN_TRIFORCE_JVS_EXIT_COMBO});

  auto* const remap = new QLineEdit{QString::fromStdString(Config::Get(Config::MAIN_TRIFORCE_JVS_REMAP))};
  remap->setPlaceholderText(QStringLiteral("p1.1.0>p1.1.5"));
  remap->setToolTip(
      tr("Buttons moved to the inputs the game expects: FROM>TO, separated by commas. Each is "
         "pPLAYER.BYTE.BIT or sys.BIT (BIT 7 = top bit); FROM can be \"off\". On a Maximum Tune "
         "cabinet, p1.1.0>p1.1.5 makes Mode Change Mario Kart's Item button."));
  connect(remap, &QLineEdit::editingFinished, remap, [remap] {
    Config::SetBaseOrCurrent(Config::MAIN_TRIFORCE_JVS_REMAP, remap->text().trimmed().toStdString());
  });
  jvs_layout->addRow(tr("Button remap:"), remap);

  auto* const jvs_note = new QLabel{
      tr("The game reads the real controls and drives the real lamps and outputs (with a Namco "
         "FCA, the steering board's POWER too: set the POWER line above to None). Close "
         "BackForceFeeder or anything else using this port first. Takes effect when a game "
         "starts.")};
  jvs_note->setWordWrap(true);
  jvs_layout->addRow(jvs_note);

  main_layout->addStretch(1);
}

IPRedirectionsDialog::IPRedirectionsDialog(QWidget* parent) : QDialog{parent}
{
  setWindowTitle(tr("IP Address Redirections"));

  auto* const main_layout = new QVBoxLayout{this};

  auto* const load_default_button = new QPushButton(tr("Default"));
  connect(load_default_button, &QPushButton::clicked, this, &IPRedirectionsDialog::LoadDefault);

  auto* const clear_button = new QPushButton(tr("Clear"));
  connect(clear_button, &QPushButton::clicked, this, &IPRedirectionsDialog::OnClear);

  m_ip_redirections_table = new QTableWidget;
  main_layout->addWidget(m_ip_redirections_table);

  m_ip_redirections_table->setColumnCount(3);
  m_ip_redirections_table->setHorizontalHeaderLabels(
      {tr("Emulated"), tr("Real"), tr("Description")});
  m_ip_redirections_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  m_ip_redirections_table->setSizeAdjustPolicy(QTableWidget::AdjustToContents);

  m_ip_redirections_table->setEditTriggers(QAbstractItemView::DoubleClicked |
                                           QAbstractItemView::EditKeyPressed);

  auto* const button_box = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
  main_layout->addWidget(button_box);

  button_box->addButton(load_default_button, QDialogButtonBox::ActionRole);
  button_box->addButton(clear_button, QDialogButtonBox::ActionRole);

  connect(button_box, &QDialogButtonBox::accepted, this, &IPRedirectionsDialog::accept);
  connect(button_box, &QDialogButtonBox::rejected, this, &IPRedirectionsDialog::reject);

  connect(this, &IPRedirectionsDialog::accepted, this, &IPRedirectionsDialog::SaveConfig);

  connect(m_ip_redirections_table, &QTableWidget::itemChanged, this,
          [this](QTableWidgetItem* item) {
            const int row_count = m_ip_redirections_table->rowCount();
            const bool is_last_row = item->row() == row_count - 1;
            if (is_last_row)
            {
              if (!item->text().isEmpty())
                m_ip_redirections_table->insertRow(row_count);
            }
            else if (item->column() != COLUMN_DESCRIPTION && item->text().isEmpty())
            {
              // Just remove inner rows that have text erased.
              // This UX could be less weird, but it's good enough for now.
              m_ip_redirections_table->removeRow(item->row());
            }
          });

  LoadConfig();

  QtUtils::AdjustSizeWithinScreen(this);
}

void IPRedirectionsDialog::LoadConfig()
{
  m_ip_redirections_table->setRowCount(0);

  // Add the final empty row.
  m_ip_redirections_table->insertRow(0);

  int row = 0;

  const auto ip_redirections_str = Config::Get(Config::MAIN_TRIFORCE_IP_REDIRECTIONS);
  for (auto&& ip_pair : ip_redirections_str | std::views::split(','))
  {
    const auto ip_pair_str = std::string_view{ip_pair};
    const auto parsed = AMMediaboard::ParseIPRedirection(ip_pair_str);
    if (!parsed.has_value())
    {
      ERROR_LOG_FMT(COMMON, "Bad IP redirection string: {}", ip_pair_str);
      continue;
    }

    m_ip_redirections_table->insertRow(row);

    m_ip_redirections_table->setItem(row, COLUMN_EMULATED,
                                     new QTableWidgetItem(QString::fromUtf8(parsed->original)));
    m_ip_redirections_table->setItem(row, COLUMN_REAL,
                                     new QTableWidgetItem(QString::fromUtf8(parsed->replacement)));
    m_ip_redirections_table->setItem(row, COLUMN_DESCRIPTION,
                                     new QTableWidgetItem(QString::fromUtf8(parsed->description)));

    ++row;
  }
}

void IPRedirectionsDialog::SaveConfig() const
{
  // Ignore our empty row.
  const int row_count = m_ip_redirections_table->rowCount() - 1;

  std::vector<std::string> replacements(row_count);
  for (int row = 0; row < row_count; ++row)
  {
    auto* const original_item = m_ip_redirections_table->item(row, COLUMN_EMULATED);
    auto* const replacement_item = m_ip_redirections_table->item(row, COLUMN_REAL);

    // Skip incomplete rows.
    if (original_item == nullptr || replacement_item == nullptr)
      continue;

    replacements[row] = fmt::format("{}={}", StripWhitespace(original_item->text().toStdString()),
                                    replacement_item->text().toStdString());

    auto* const description_item = m_ip_redirections_table->item(row, COLUMN_DESCRIPTION);
    if (description_item == nullptr)
      continue;

    const auto description = description_item->text().toStdString();

    if (!description.empty())
      (replacements[row] += ' ') += description;
  }

  Config::SetBaseOrCurrent(Config::MAIN_TRIFORCE_IP_REDIRECTIONS,
                           fmt::format("{}", fmt::join(replacements, ",")));
}

void IPRedirectionsDialog::LoadDefault()
{
  // This alters the config before "OK" is pressed. Bad UX..

  Config::SetBaseOrCurrent(Config::MAIN_TRIFORCE_IP_REDIRECTIONS, Config::DefaultState{});

  LoadConfig();
}

void IPRedirectionsDialog::OnClear()
{
  m_ip_redirections_table->setRowCount(0);
  // Add the final empty row.
  m_ip_redirections_table->insertRow(0);
}
