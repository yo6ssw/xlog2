// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2025 Adrian Scripcă (YO6SSW)

#include "QtLogPage.h"

#include <QCheckBox>
#include <QComboBox>
#include <QGridLayout>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPushButton>
#include <QSortFilterProxyModel>
#include <QTableView>
#include <QVBoxLayout>

#include "Bands.h"
#include "StrUtil.h"

namespace {
// Stable column ids in logical (model) order — identical to the gtkmm view's
// ids, so a saved layout is interchangeable between the two backends.
const char* const kColIds[] = {"date",  "on",   "off",  "call",   "country",
                               "cont",  "band", "mode", "freq",   "rst_s",
                               "rst_r", "name", "qth",  "loc",    "pwr",
                               "qsl",   "lotw", "cqz",  "comment"};
constexpr int kColCount =
    static_cast<int>(sizeof(kColIds) / sizeof(kColIds[0]));

int logicalForId(const std::string& id) {
  for (int i = 0; i < kColCount; ++i)
    if (id == kColIds[i]) return i;
  return -1;
}
}  // namespace

QtLogPage::QtLogPage(QWidget* parent) : QWidget(parent), presenter_(*this) {
  // Bridge the presenter's shell-facing hooks to Qt signals.
  presenter_.onChanged = [this]() { emit changed(); };
  presenter_.onStatus = [this](const std::string& s) {
    emit status(QString::fromStdString(s));
  };
  presenter_.onLookupCall = [this](const std::string& c) {
    emit lookupCall(QString::fromStdString(c));
  };
  presenter_.onSendCw = [this](const std::string& t) {
    emit sendCw(QString::fromStdString(t));
  };
  presenter_.onAbortCw = [this]() { emit abortCw(); };
  presenter_.onLocator = [this](const std::string& g) {
    emit locatorChanged(QString::fromStdString(g));
  };

  buildUi();
  presenter_.start();  // populate rows + reset the form (widgets now exist)
}

static QLineEdit* addField(QGridLayout* grid, const QString& label, int row,
                           int col) {
  auto* l = new QLabel(label);
  l->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  auto* e = new QLineEdit;
  grid->addWidget(l, row, col * 2);
  grid->addWidget(e, row, col * 2 + 1);
  return e;
}

void QtLogPage::buildUi() {
  auto* outer = new QVBoxLayout(this);

  // Search field (hidden until "Find").
  search_ = new QLineEdit;
  search_->setPlaceholderText(
      "Search log — call, name, QTH, locator, comment, band, mode…");
  search_->setClearButtonEnabled(true);
  search_->hide();
  outer->addWidget(search_);

  // Log table.
  model_ = new QsoTableModel(this);
  proxy_ = new QSortFilterProxyModel(this);
  proxy_->setSourceModel(model_);
  proxy_->setFilterKeyColumn(-1);  // match against every column
  proxy_->setFilterCaseSensitivity(Qt::CaseInsensitive);
  table_ = new QTableView;
  table_->setModel(proxy_);
  table_->setSelectionBehavior(QAbstractItemView::SelectRows);
  table_->setSelectionMode(QAbstractItemView::SingleSelection);
  table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
  table_->setSortingEnabled(true);
  // setSortingEnabled() defaults the sort indicator to column 0 descending,
  // which would put the newest QSO on top. Revert to the model's source order
  // (LogBook's date,time_on,id ascending → newest at the bottom, like gtkmm);
  // the user can still click a header to sort.
  table_->sortByColumn(-1, Qt::AscendingOrder);
  table_->verticalHeader()->setVisible(false);
  auto* header = table_->horizontalHeader();
  header->setStretchLastSection(true);
  header->setSectionsMovable(true);  // drag to reorder
  // Right-click the header to toggle column visibility (parity with the gtkmm
  // header context menu).
  header->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(header, &QWidget::customContextMenuRequested, this,
          [this, header](const QPoint& pos) {
            QMenu menu;
            for (int i = 0; i < kColCount; ++i) {
              auto* a = menu.addAction(
                  model_->headerData(i, Qt::Horizontal, Qt::DisplayRole)
                      .toString());
              a->setCheckable(true);
              a->setChecked(!header->isSectionHidden(i));
              connect(a, &QAction::toggled, this, [header, i](bool on) {
                header->setSectionHidden(i, !on);
              });
            }
            menu.exec(header->mapToGlobal(pos));
          });
  outer->addWidget(table_, 1);

  // Right-click a row for the Delete / Move to context menu.
  table_->setContextMenuPolicy(Qt::CustomContextMenu);
  connect(table_, &QWidget::customContextMenuRequested, this,
          [this](const QPoint& pos) { showRowContextMenu(pos); });

  connect(search_, &QLineEdit::textChanged, this,
          [this](const QString& t) { proxy_->setFilterFixedString(t); });
  connect(table_->selectionModel(), &QItemSelectionModel::selectionChanged,
          this, [this]() { onSelectionChanged(); });

  // Entry form.
  auto* box = new QGroupBox("QSO entry");
  auto* grid = new QGridLayout(box);

  date_ = addField(grid, "Date (UTC)", 0, 0);
  timeOn_ = addField(grid, "Time on (UTC)", 0, 1);
  timeOff_ = addField(grid, "Time off (UTC)", 0, 2);
  auto* nowButton = new QPushButton("Now");
  grid->addWidget(nowButton, 0, 6);

  call_ = addField(grid, "Call", 1, 0);
  auto* lookupButton = new QPushButton("QRZ");
  lookupButton->setToolTip("Look up this callsign on QRZ.com");
  grid->addWidget(lookupButton, 1, 6);

  auto* bandLabel = new QLabel("Band");
  bandLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  band_ = new QComboBox;
  grid->addWidget(bandLabel, 1, 2);
  grid->addWidget(band_, 1, 3);
  auto* modeLabel = new QLabel("Mode");
  modeLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  mode_ = new QComboBox;
  grid->addWidget(modeLabel, 1, 4);
  grid->addWidget(mode_, 1, 5);
  band_->addItem("");
  for (const auto& b : bands::names())
    band_->addItem(QString::fromStdString(b));
  mode_->addItem("");
  for (const auto& m : bands::modes())
    mode_->addItem(QString::fromStdString(m));

  freq_ = addField(grid, "Freq MHz", 2, 0);
  rstSent_ = addField(grid, "RST sent", 2, 1);
  rstRcvd_ = addField(grid, "RST rcvd", 2, 2);
  name_ = addField(grid, "Name", 3, 0);
  qth_ = addField(grid, "QTH", 3, 1);
  locator_ = addField(grid, "Locator", 3, 2);
  power_ = addField(grid, "Power W", 4, 0);
  qslSent_ = new QCheckBox("QSL sent");
  qslRcvd_ = new QCheckBox("QSL rcvd");
  grid->addWidget(qslSent_, 4, 3);
  grid->addWidget(qslRcvd_, 4, 5);

  auto* commentLabel = new QLabel("Comment");
  commentLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
  comment_ = new QLineEdit;
  grid->addWidget(commentLabel, 5, 0);
  grid->addWidget(comment_, 5, 1, 1, 5);

  dxccLabel_ = new QLabel;
  grid->addWidget(dxccLabel_, 6, 1, 1, 5);
  dupeLabel_ = new QLabel;
  dupeLabel_->setStyleSheet("color: #b00;");
  grid->addWidget(dupeLabel_, 7, 0, 1, 6);
  // Worked-before strip: previous QSOs with the station being typed. Always
  // present (one line reserved) so the form doesn't jump as it fills in.
  workedLabel_ = new QLabel;
  workedLabel_->setTextFormat(Qt::RichText);
  workedLabel_->setWordWrap(true);
  workedLabel_->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  workedLabel_->setMinimumHeight(workedLabel_->fontMetrics().lineSpacing() *
                                 (1 + WorkedBefore::kRecent));
  workedLabel_->installEventFilter(this);
  grid->addWidget(workedLabel_, 8, 0, 1, 7);
  name_->installEventFilter(this);
  qth_->installEventFilter(this);

  addButton_ = new QPushButton("Add QSO");
  deleteButton_ = new QPushButton("Delete");
  auto* clearButton = new QPushButton("Clear");
  deleteButton_->setEnabled(false);
  auto* buttons = new QHBoxLayout;
  buttons->addStretch();
  buttons->addWidget(clearButton);
  buttons->addWidget(deleteButton_);
  buttons->addWidget(addButton_);
  grid->addLayout(buttons, 9, 0, 1, 7);

  // Keyer bar.
  auto* keyerBar = new QHBoxLayout;
  keyerBar->addWidget(new QLabel("Keyer:"));
  for (int i = 0; i < 9; ++i) {
    auto* b = new QPushButton(QString("F%1").arg(i + 1));
    b->setEnabled(false);
    connect(b, &QPushButton::clicked, this,
            [this, i]() { presenter_.onSendCwClicked(i); });
    cwButtons_[i] = b;
    keyerBar->addWidget(b);
    // The F1..F9 keyboard accelerators are registered once on QtMainWindow
    // (window-wide), so they fire from anywhere in the window — including the
    // DX-cluster dock — routed to the active tab. See QtMainWindow.
  }
  auto* stopButton = new QPushButton("Stop");
  connect(stopButton, &QPushButton::clicked, this,
          [this]() { presenter_.onAbortCwClicked(); });
  keyerBar->addWidget(stopButton);
  keyerBar->addStretch();
  grid->addLayout(keyerBar, 10, 0, 1, 7);

  outer->addWidget(box);

  // Wire user events to the presenter.
  connect(addButton_, &QPushButton::clicked, this,
          [this]() { presenter_.onAddOrUpdate(); });
  connect(deleteButton_, &QPushButton::clicked, this,
          [this]() { presenter_.onDelete(); });
  connect(clearButton, &QPushButton::clicked, this,
          [this]() { presenter_.onClear(); });
  connect(nowButton, &QPushButton::clicked, this,
          [this]() { presenter_.onSetNow(); });
  connect(lookupButton, &QPushButton::clicked, this,
          [this]() { presenter_.onLookupCallClicked(); });
  connect(call_, &QLineEdit::returnPressed, this,
          [this]() { presenter_.onAddOrUpdate(); });
  connect(call_, &QLineEdit::textChanged, this, [this]() {
    if (!loadingForm_) presenter_.onCallChanged();
  });
  connect(freq_, &QLineEdit::textChanged, this, [this]() {
    if (!loadingForm_) presenter_.onFreqChanged();
  });
  connect(date_, &QLineEdit::textChanged, this, [this]() {
    if (!loadingForm_) presenter_.onDupeKeyChanged();
  });
  connect(band_, &QComboBox::currentIndexChanged, this, [this]() {
    if (!loadingForm_) presenter_.onDupeKeyChanged();
  });
  connect(mode_, &QComboBox::currentIndexChanged, this, [this]() {
    if (!loadingForm_) presenter_.onDupeKeyChanged();
  });
  connect(locator_, &QLineEdit::textChanged, this, [this]() {
    if (!loadingForm_) presenter_.onLocatorChanged();
  });
}

void QtLogPage::onSelectionChanged() {
  const auto sel = table_->selectionModel()->selectedRows();
  if (sel.isEmpty()) return;
  const int sourceRow = proxy_->mapToSource(sel.first()).row();
  presenter_.onRowSelected(model_->idAt(sourceRow));
}

void QtLogPage::showRowContextMenu(const QPoint& pos) {
  const QModelIndex idx = table_->indexAt(pos);
  if (!idx.isValid()) return;
  table_->selectRow(idx.row());  // also loads it into the form
  const long id = model_->idAt(proxy_->mapToSource(idx).row());
  if (id == 0) return;

  QMenu menu;
  connect(menu.addAction("Delete QSO"), &QAction::triggered, this,
          [this, id]() { confirmDeleteRow(id); });

  // "Move to" lists every other open logbook (supplied by the shell).
  if (queryMoveTargets) {
    const auto targets = queryMoveTargets();
    if (!targets.empty()) {
      QMenu* sub = menu.addMenu("Move to");
      for (const auto& [title, target] : targets)
        connect(sub->addAction(QString::fromStdString(title)),
                &QAction::triggered, this, [this, id, target]() {
                  if (requestMove) requestMove(id, target);
                });
    }
  }
  menu.exec(table_->viewport()->mapToGlobal(pos));
}

void QtLogPage::confirmDeleteRow(long id) {
  const Qso* q = presenter_.findQso(id);
  if (!q) return;
  const QString call = q->call.empty() ? QStringLiteral("this QSO")
                                       : QString::fromStdString(q->call);
  if (QMessageBox::question(this, "Delete QSO",
                            QString("Delete %1?\n\nThis permanently removes "
                                    "the QSO from the logbook.")
                                .arg(call)) == QMessageBox::Yes)
    presenter_.deleteQso(id);
}

// --- ILogPageView ------------------------------------------------------------

FormData QtLogPage::formData() const {
  FormData f;
  f.date = date_->text().toStdString();
  f.time_on = timeOn_->text().toStdString();
  f.time_off = timeOff_->text().toStdString();
  f.call = call_->text().toStdString();
  f.band = band_->currentText().toStdString();
  f.mode = mode_->currentText().toStdString();
  f.freq = freq_->text().toStdString();
  f.rst_sent = rstSent_->text().toStdString();
  f.rst_rcvd = rstRcvd_->text().toStdString();
  f.name = name_->text().toStdString();
  f.qth = qth_->text().toStdString();
  f.locator = locator_->text().toStdString();
  f.power = power_->text().toStdString();
  f.comment = comment_->text().toStdString();
  f.qsl_sent = qslSent_->isChecked();
  f.qsl_rcvd = qslRcvd_->isChecked();
  return f;
}

void QtLogPage::setFormData(const FormData& f) {
  loadingForm_ = true;
  date_->setText(QString::fromStdString(f.date));
  timeOn_->setText(QString::fromStdString(f.time_on));
  timeOff_->setText(QString::fromStdString(f.time_off));
  call_->setText(QString::fromStdString(f.call));
  freq_->setText(QString::fromStdString(f.freq));
  band_->setCurrentText(QString::fromStdString(f.band));
  mode_->setCurrentText(QString::fromStdString(f.mode));
  rstSent_->setText(QString::fromStdString(f.rst_sent));
  rstRcvd_->setText(QString::fromStdString(f.rst_rcvd));
  name_->setText(QString::fromStdString(f.name));
  qth_->setText(QString::fromStdString(f.qth));
  locator_->setText(QString::fromStdString(f.locator));
  power_->setText(QString::fromStdString(f.power));
  comment_->setText(QString::fromStdString(f.comment));
  qslSent_->setChecked(f.qsl_sent);
  qslRcvd_->setChecked(f.qsl_rcvd);
  loadingForm_ = false;
}

void QtLogPage::setCall(const std::string& s) {
  call_->setText(QString::fromStdString(s));
}
void QtLogPage::setFreq(const std::string& s) {
  freq_->setText(QString::fromStdString(s));
}
void QtLogPage::setBand(const std::string& s) {
  band_->setCurrentText(QString::fromStdString(s));
}
void QtLogPage::setMode(const std::string& s) {
  mode_->setCurrentText(QString::fromStdString(s));
}

void QtLogPage::setRows(const std::vector<Qso>& qsos) { model_->setRows(qsos); }

void QtLogPage::clearSelection() { table_->selectionModel()->clearSelection(); }

void QtLogPage::setDupeWarning(const std::string& msg, bool highlight) {
  dupeLabel_->setText(QString::fromStdString(msg));
  call_->setStyleSheet(highlight ? "background:#fdd;" : QString());
}

void QtLogPage::setDxccText(const std::string& s) {
  dxccLabel_->setText(QString::fromStdString(s));
}

void QtLogPage::setWorkedBefore(const WorkedBefore& wb) {
  using Kind = WorkedBefore::Kind;
  QString html;
  for (const auto& p : wb.parts) {
    // Keep runs of spaces (the gaps between slots) from collapsing.
    QString text = QString::fromStdString(p.text).toHtmlEscaped();
    text.replace(QStringLiteral("  "), QStringLiteral("&nbsp; "));
    const char* style = nullptr;
    switch (p.kind) {
      case Kind::Plain: break;
      case Kind::Slot: style = "font-weight:bold;"; break;
      case Kind::CurrentSlot:  // already have this band/mode
        style = "font-weight:bold; color:#c64600;";
        break;
      case Kind::NewSlot: style = "font-weight:bold; color:#26a269;"; break;
      case Kind::Confirmed: style = "color:#26a269;"; break;
    }
    if (style)
      html += QStringLiteral("<span style=\"%1\">%2</span>")
                  .arg(QLatin1String(style), text);
    else
      html += text;
  }
  for (const auto& line : wb.recent) {
    QString text = QString::fromStdString(line).toHtmlEscaped();
    text.replace(QStringLiteral("  "), QStringLiteral("&nbsp; "));
    html += QStringLiteral("<br><span style=\"color:gray;\">%1</span>").arg(text);
  }
  workedLabel_->setText(html);
  const bool any = wb.count > 0;
  workedLabel_->setCursor(any ? Qt::PointingHandCursor : Qt::ArrowCursor);
  workedLabel_->setToolTip(
      any ? QStringLiteral("Click or press F12 to show only this station's "
                           "QSOs in the log; again to show everything.")
          : QString());
  // Greyed suggestions from the last contact; Tab accepts (see eventFilter).
  name_->setPlaceholderText(QString::fromStdString(wb.name));
  qth_->setPlaceholderText(QString::fromStdString(wb.qth));
}

std::string QtLogPage::searchQuery() const {
  return search_->isVisible() ? search_->text().toStdString() : std::string();
}

void QtLogPage::setSearchQuery(const std::string& q) {
  if (q.empty()) {
    search_->clear();
    search_->hide();
  } else {
    search_->setText(QString::fromStdString(q));
    search_->show();  // focus stays where it is
  }
}

bool QtLogPage::eventFilter(QObject* obj, QEvent* ev) {
  if (obj == workedLabel_ && ev->type() == QEvent::MouseButtonRelease &&
      !workedLabel_->text().isEmpty()) {
    presenter_.onToggleStationHistory();
    return true;
  }
  if ((obj == name_ || obj == qth_) && ev->type() == QEvent::KeyPress) {
    auto* ke = static_cast<QKeyEvent*>(ev);
    auto* edit = static_cast<QLineEdit*>(obj);
    if (ke->key() == Qt::Key_Tab && ke->modifiers() == Qt::NoModifier &&
        edit->text().isEmpty() && !edit->placeholderText().isEmpty())
      edit->setText(edit->placeholderText());  // then Tab moves on as usual
  }
  return QWidget::eventFilter(obj, ev);
}

void QtLogPage::setEditing(bool editing) {
  addButton_->setText(editing ? "Update QSO" : "Add QSO");
  deleteButton_->setEnabled(editing);
}

void QtLogPage::setCwButtons(const std::array<std::string, 9>& messages) {
  for (int i = 0; i < 9; ++i) {
    const bool has = !messages[i].empty();
    cwButtons_[i]->setEnabled(has);
    cwButtons_[i]->setToolTip(has ? QString::fromStdString(messages[i])
                                  : "(no message set)");
  }
}

void QtLogPage::focusCall() { call_->setFocus(); }

void QtLogPage::showSearch() {
  search_->show();
  search_->setFocus();
}

// --- column layout -----------------------------------------------------------

void QtLogPage::applyColumnLayout(const IniFile& ini) {
  auto* h = table_->horizontalHeader();
  for (int i = 0; i < kColCount; ++i) {
    const std::string id = kColIds[i];
    if (ini.hasKey("width", id)) {
      const int w = ini.getInt("width", id, 0);
      if (w > 0) h->resizeSection(i, w);
    }
    if (ini.hasKey("visible", id))
      h->setSectionHidden(i, !ini.getBool("visible", id, true));
  }
  if (ini.hasKey("columns", "order")) {
    int target = 0;
    for (const auto& id :
         strutil::splitSemicolons(ini.getString("columns", "order"))) {
      const int logical = logicalForId(id);
      if (logical < 0) continue;
      const int cur = h->visualIndex(logical);
      if (cur >= 0 && cur != target) h->moveSection(cur, target);
      ++target;
    }
  }
}

void QtLogPage::storeColumnLayout(IniFile& ini) const {
  auto* h = table_->horizontalHeader();
  std::string order;
  for (int v = 0; v < kColCount; ++v) {
    const int logical = h->logicalIndex(v);
    if (logical < 0 || logical >= kColCount) continue;
    if (!order.empty()) order += ';';
    order += kColIds[logical];
  }
  ini.setString("columns", "order", order);
  for (int i = 0; i < kColCount; ++i) {
    const int w = h->sectionSize(i);
    if (w > 0) ini.setInt("width", kColIds[i], w);
    ini.setBool("visible", kColIds[i], !h->isSectionHidden(i));
  }
}
