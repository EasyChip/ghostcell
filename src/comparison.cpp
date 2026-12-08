#include "comparison.h"
#include <QHeaderView>
#include <QPushButton>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QJsonDocument>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace gc {
namespace {
QString describeValue(const QJsonValue &value) {
  if (value.isNull() || value.isUndefined())
    return "Absent";
  if (value.isString())
    return value.toString();
  if (value.isArray()) {
    QStringList values;
    for (const auto &part : value.toArray())
      values << describeValue(part);
    return values.join(", ");
  }
  auto obj = value.toObject();
  QStringList lines, attributes;
  for (QString key : {"direction", "use", "pg_type"})
    if (obj.contains(key))
      attributes << obj.value(key).toString();
  if (!attributes.isEmpty())
    lines << attributes.join(" · ");
  for (const auto &shape : obj.value("geometry").toArray()) {
    auto g = shape.toObject();
    auto polygon = g.contains("polygon");
    lines << g.value("layer").toString() + (polygon ? " polygon  " : " rect  ") +
                 describeValue(g.value(polygon ? "polygon" : "rect")) + " µm";
  }
  if (!lines.isEmpty())
    return lines.join('\n');
  if (obj.contains("layers"))
    return describeValue(obj.value("layers"));
  return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}
} // namespace
ComparisonView::ComparisonView(std::function<void(QString)> activateFinding) {
  auto layout = new QVBoxLayout(this);
  summary_ = new QLabel;
  summary_->setObjectName("comparisonTitle");
  summary_->setTextFormat(Qt::PlainText);
  summary_->setWordWrap(true);
  auto font = summary_->font();
  font.setBold(true);
  summary_->setFont(font);
  checks_ = new QLabel;
  checks_->setWordWrap(true);
  search_ = new QLineEdit;
  search_->setClearButtonEnabled(true);
  search_->setPlaceholderText("Filter by pin, finding, or changed field");
  details_ = new QPlainTextEdit;
  details_->setReadOnly(true);
  details_->setMaximumHeight(145);
  table_ = new QTreeWidget;
  table_->setObjectName("findings");
  table_->setHeaderLabels({"Finding", "Count", "Pin", "Changed fields", "Reference", "Candidate"});
  table_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
  table_->setAlternatingRowColors(true);
  table_->setUniformRowHeights(true);
  layout->addWidget(summary_);
  layout->addWidget(checks_);
  layout->addWidget(search_);
  layout->addWidget(table_);
  empty_ = new QLabel;
  empty_->setWordWrap(true);
  layout->addWidget(empty_);
  locate_ = new QPushButton("Show on layout");
  layout->addWidget(locate_, 0, Qt::AlignLeft);
  connect(locate_, &QPushButton::clicked, this, [this, activateFinding] {
    if (auto current = table_->currentItem(); current && current->parent())
      activateFinding(current->text(2));
  });
  layout->addWidget(details_);
  connect(search_, &QLineEdit::textChanged, this, [this] { filterRows(); });
  connect(table_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) {
    details_->clear();
    locate_->hide();
    details_->setVisible(item && item->parent());
    if (!item || !item->parent())
      return;
    auto row = report_["findings"].toArray().at(item->data(0, Qt::UserRole).toInt()).toObject();
    auto pin = row["pin"].toString();
    auto pair = report_["pins"].toObject();
    QStringList values;
    for (QString side : {"reference", "compare"}) {
      auto pins = pair.value(side).toObject();
      values << (side == "compare" ? "Candidate" : "Reference")
             << describeValue(pins.contains(pin) ? pins.value(pin) : row.value(side));
    }
    details_->setPlainText(values.join('\n'));
    locate_->setVisible(report_.value("schema") == "ghostcell-lef-compare-v1");
  });
  connect(table_, &QTreeWidget::itemActivated, this, [activateFinding](QTreeWidgetItem *item) {
    if (item->parent())
      activateFinding(item->text(2));
  });
  clear();
}

void ComparisonView::filterRows() {
  auto query = search_->text().trimmed();
  int total = 0;
  for (int i = 0; i < table_->topLevelItemCount(); ++i) {
    auto group = table_->topLevelItem(i);
    int hits = 0;
    for (int j = 0; j < group->childCount(); ++j) {
      auto item = group->child(j);
      bool hit = query.isEmpty() || group->text(0).contains(query, Qt::CaseInsensitive);
      for (int k = 0; k < item->columnCount(); ++k)
        hit |= item->text(k).contains(query, Qt::CaseInsensitive);
      item->setHidden(!hit);
      hits += hit;
    }
    total += hits;
    group->setHidden(!query.isEmpty() && !hits);
    if (!query.isEmpty() && hits)
      group->setExpanded(true);
  }
  auto current = table_->currentItem();
  if (current && (current->isHidden() || (current->parent() && current->parent()->isHidden())))
    table_->setCurrentItem(nullptr);
  empty_->setText(query.isEmpty() ? "No differences found." : "No findings match this filter.");
  empty_->setVisible(!report_.isEmpty() && total == 0);
}
void ComparisonView::clear() {
  report_ = {};
  search_->clear();
  details_->hide();
  summary_->setText("No comparison loaded");
  checks_->hide();
  table_->clear();
  locate_->hide();
  empty_->hide();
}

void ComparisonView::setReport(const Object &report) {
  table_->clear();
  report_ = report;
  search_->clear();
  locate_->hide();
  details_->hide();
  auto group = [&](QString name) {
    auto item = new QTreeWidgetItem(table_, {name});
    item->setFont(0, summary_->font());
    return item;
  };
  auto macro = group("Macro findings");
  auto changed = group("Changed pins");
  auto missing = group("Missing from candidate");
  auto extra = group("Extra in candidate");
  auto findings = report["findings"].toArray();
  bool comparedPins = true;
  int index = 0;
  for (auto value : findings) {
    auto row = value.toObject();
    auto type = row["type"].toString();
    auto parent = macro;
    if (type == "pin_changed")
      parent = changed;
    else if (type == "pin_missing_from_compare")
      parent = missing;
    else if (type == "pin_missing_from_reference")
      parent = extra;
    else if (type == "macro_missing_from_reference" || type == "macro_missing_from_compare")
      comparedPins = false;
    QStringList fields;
    for (auto field : row["fields"].toArray())
      fields << field.toString();
    auto describe = [&](QString side) -> QString {
      auto value = row.value(side);
      if (value.isString())
        return value.toString();
      if (value.isArray()) {
        QStringList list;
        for (auto v : value.toArray()) {
          if (!v.isString())
            return QString("%1 shapes").arg(value.toArray().size());
          list << v.toString();
        }
        return list.join(" × ");
      }
      if (!value.isObject())
        return "—";
      auto obj = value.toObject(), stats = obj.value("stats").toObject();
      if (stats.isEmpty())
        stats = obj;
      QStringList info;
      for (QString key : {"direction", "use", "pg_type"})
        if (obj.contains(key))
          info << obj[key].toString();
      QStringList layers;
      for (auto l : stats["layers"].toArray())
        layers << l.toString();
      if (!layers.isEmpty())
        info << layers.join(", ");
      if (stats.contains("rect_count"))
        info << QString("%1 %2")
                    .arg(stats["rect_count"].toInt())
                    .arg(stats["rect_count"].toInt() == 1 ? "shape" : "shapes");
      return info.join(" · ");
    };
    auto label = type;
    label.replace('_', ' ');
    if (!label.isEmpty())
      label[0] = label.at(0).toUpper();
    auto item = new QTreeWidgetItem(parent, {label,
                                             {},
                                             row["pin"].toString(),
                                             fields.join(", "),
                                             describe("reference"),
                                             describe("compare")});
    item->setData(0, Qt::UserRole, index++);
  }
  for (auto item : {macro, changed, missing, extra}) {
    item->setText(1, item == macro || comparedPins ? QString::number(item->childCount()) : "—");
    item->setExpanded(true);
  }
  int pins = changed->childCount() + missing->childCount() + extra->childCount();
  QStringList summary{
      report["macro"].toString(),
      report["status"] == "PASS" ? "PASS · Files match" : "FAIL · Differences found",
      QString::number(findings.size()) + (findings.size() == 1 ? " finding" : " findings"),
      comparedPins ? QString::number(pins) + (pins == 1 ? " pin mismatch" : " pin mismatches")
                   : "Pins not compared"};
  summary_->setText(summary.join("  ·  "));
  auto outcome = [&](QString key) -> QString {
    auto match = report[key].toObject().value("match");
    if (!match.isBool())
      return "Not compared";
    return match.toBool() ? "Match" : "Mismatch";
  };
  checks_->setText("Macro size: " + outcome("size") + "     Overlap: " + outcome("overlap"));
  auto dims = [&](QString side) {
    QStringList values;
    for (auto v : report["size"].toObject()[side].toArray())
      values << v.toString();
    return values.join(" × ");
  };
  if (!dims("reference").isEmpty())
    checks_->setText(checks_->text() + "     Reference " + dims("reference") + " µm · Candidate " +
                     dims("compare") + " µm");
  if (report["schema"] == "ghostcell-lib-interface-compare-v1")
    checks_->setText("Liberty interface · pin directions, supply roles and nominal voltage");
  filterRows();
  for (auto group : {changed, missing, extra, macro})
    if (group->childCount()) {
      table_->setCurrentItem(group->child(0));
      break;
    }
  checks_->show();
}
} // namespace gc
