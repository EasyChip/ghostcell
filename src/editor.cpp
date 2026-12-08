#include "editor.h"
#include "engine.h"
#include <QtWidgets>
#include <cmath>

namespace gc {
static QString keywordValue(QString text, QString key) {
  return QRegularExpression("^[ \\t]*" + key + "[ \\t]+([^;\\r\\n]+?)[ \\t]*;",
                            QRegularExpression::MultilineOption)
      .match(text)
      .captured(1);
}
static QString replaceProperty(QString block, QString key, QString value) {
  QRegularExpression re("(^[ \\t]*" + key + "[ \\t]+)([^;\\r\\n]+?)([ \\t]*;)",
                        QRegularExpression::MultilineOption);
  auto m = re.match(block);
  if (m.hasMatch())
    block.replace(m.capturedStart(2), m.capturedLength(2), value);
  else
    block.insert(block.indexOf('\n') + 1, "    " + key + " " + value + " ;\n");
  return block;
}
QString setPinProperty(QString block, QString key, QString value) {
  key = key.toUpper();
  value = value.toUpper();
  if (key == "DIRECTION" &&
      !QStringList{"INPUT", "OUTPUT", "INOUT", "FEEDTHRU", "OUTPUT TRISTATE"}.contains(value))
    throw Error("Invalid LEF direction");
  if (key == "USE" &&
      !QStringList{"SIGNAL", "POWER", "GROUND", "CLOCK", "ANALOG", "TIEOFF", "SCAN", "RESET"}
           .contains(value))
    throw Error("Invalid LEF use");
  if (key != "DIRECTION" && key != "USE")
    throw Error("Expected DIRECTION or USE");
  return replaceProperty(block, key, value);
}
std::optional<QString> propertyDialog(QWidget *parent, const QString &original, bool pin) {
  QDialog dialog(parent);
  dialog.setWindowTitle(pin ? "Pin properties" : "Macro properties");
  dialog.resize(660, 420);
  auto layout = new QVBoxLayout(&dialog);
  auto form = new QFormLayout;
  layout->addLayout(form);
  QString name = original.section('\n', 0, 0).simplified().section(' ', 1);
  QLineEdit first(pin ? name : keywordValue(original, "CLASS")),
      second(keywordValue(original, pin ? "DIRECTION" : "SIZE")),
      use(keywordValue(original, "USE"));
  form->addRow(pin ? "Pin name" : "Class", &first);
  form->addRow(pin ? "Direction" : "Size (width BY height)", &second);
  if (pin)
    form->addRow("Use", &use);
  auto table = new QTableWidget(0, 5);
  table->setHorizontalHeaderLabels({"Layer", "X min", "Y min", "X max", "Y max"});
  table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
  layout->addWidget(new QLabel(pin ? "Port rectangles" : "Obstruction rectangles"));
  layout->addWidget(table);
  auto lines = original.split('\n');
  QString layer;
  bool inShape = false;
  QMap<int, QStringList> rows;
  int insertBefore = -1;
  auto addRow = [&](QStringList fields, int sourceLine) {
    int row = table->rowCount();
    table->insertRow(row);
    for (int i = 0; i < 5; i++)
      table->setItem(row, i, new QTableWidgetItem(fields.value(i)));
    table->item(row, 0)->setData(Qt::UserRole, sourceLine);
  };
  for (int i = 0; i < lines.size(); i++) {
    auto s = lines[i].section('#', 0, 0).simplified();
    if ((s == "PORT" && pin) || (s == "OBS" && !pin)) {
      inShape = true;
      layer.clear();
      continue;
    }
    if (!inShape)
      continue;
    if (s == "END") {
      insertBefore = i;
      inShape = false;
      continue;
    }
    if (s.endsWith(';'))
      s.chop(1);
    auto w = s.simplified().split(' ');
    if (w[0] == "LAYER")
      layer = w.value(1);
    if (w[0] == "RECT" && w.size() == 5) {
      w[0] = layer;
      rows[i] = w;
      addRow(w, i);
    }
  }
  auto buttons = new QHBoxLayout;
  layout->addLayout(buttons);
  auto add = new QPushButton("Add rectangle"), remove = new QPushButton("Remove rectangle");
  buttons->addWidget(add);
  buttons->addWidget(remove);
  buttons->addStretch();
  QObject::connect(add, &QPushButton::clicked, &dialog,
                   [&] { addRow({layer, "0", "0", "1", "1"}, -1); });
  QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
    if (table->currentRow() >= 0)
      table->removeRow(table->currentRow());
  });
  auto ok = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
  layout->addWidget(ok);
  QObject::connect(ok, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
  QObject::connect(ok, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  if (dialog.exec() != QDialog::Accepted)
    return {};
  QMap<int, QString> changed;
  QStringList extra;
  for (int row = 0; row < table->rowCount(); row++) {
    QStringList w;
    for (int c = 0; c < 5; c++)
      w << table->item(row, c)->text().trimmed();
    auto idx = table->item(row, 0)->data(Qt::UserRole).toInt();
    if (!QRegularExpression("^[^\\s;]+$").match(w[0]).hasMatch())
      throw Error("Enter a routing layer for every rectangle");
    for (int i = 1; i <= 4; i++) {
      bool valid;
      double x = w[i].toDouble(&valid);
      if (!valid || !std::isfinite(x))
        throw Error("Invalid rectangle coordinate");
    }
    if (w[3].toDouble() <= w[1].toDouble() || w[4].toDouble() <= w[2].toDouble())
      throw Error("Rectangle must have positive area");
    QString rect = "        RECT " + w.mid(1).join(' ') + " ;";
    if (idx < 0) {
      extra << "      LAYER " + w[0] + " ;" << rect;
      continue;
    }
    if (rows[idx] == w)
      changed[idx] = lines[idx];
    else if (rows[idx][0] == w[0])
      changed[idx] = rect;
    else
      changed[idx] = "      LAYER " + w[0] + " ;\n" + rect + "\n      LAYER " + rows[idx][0] + " ;";
  }
  QStringList out;
  for (int i = 0; i < lines.size(); i++) {
    if (i == insertBefore)
      out << extra;
    if (i == lines.size() - 1 && insertBefore == -1 && !extra.isEmpty())
      out << (pin ? "    PORT" : "  OBS") << extra << "    END";
    if (!rows.contains(i))
      out << lines[i];
    else if (changed.contains(i))
      out << changed[i];
  }
  QString block = out.join('\n');
  if (pin) {
    auto renamed = first.text().trimmed();
    if (!QRegularExpression("^[^\\s;]+$").match(renamed).hasMatch())
      throw Error("Invalid pin name");
    if (renamed != name) {
      out[0].replace(out[0].lastIndexOf(name), name.size(), renamed);
      auto &end = out.last();
      end.replace(end.lastIndexOf(name), name.size(), renamed);
      block = out.join('\n');
    }
    if (second.text() != keywordValue(original, "DIRECTION"))
      block = setPinProperty(block, "DIRECTION", second.text());
    if (use.text() != keywordValue(original, "USE"))
      block = setPinProperty(block, "USE", use.text());
  } else {
    if (first.text() != keywordValue(original, "CLASS"))
      block = replaceProperty(block, "CLASS", first.text().trimmed().toUpper());
    if (second.text() != keywordValue(original, "SIZE")) {
      auto words = second.text().simplified().toUpper().split(' ');
      if (words.size() != 3 || words[1] != "BY" ||
          !(words[0].toDouble() > 0 && words[2].toDouble() > 0))
        throw Error("Enter a positive width BY height");
      block = replaceProperty(block, "SIZE", words.join(' '));
    }
  }
  return block;
}
} // namespace gc
