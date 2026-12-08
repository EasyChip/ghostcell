#include "comparison.h"
#include <QApplication>
#include <QLabel>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QTreeWidget>
#include <iostream>

using namespace gc;

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  QString selected;
  ComparisonView view([&](QString pin) { selected = pin; });
  auto table = view.findChild<QTreeWidget *>();
  auto hasText = [&](QString text) {
    for (auto label : view.findChildren<QLabel *>())
      if (!label->isHidden() && label->text().contains(text))
        return true;
    return false;
  };
  auto counts = [&] {
    QStringList values;
    for (int i = 0; i < table->topLevelItemCount(); ++i)
      values << table->topLevelItem(i)->text(1);
    return values.join(",");
  };
  Object report{
      {"macro", "block"},
      {"status", "FAIL"},
      {"size", Object{{"match", false}}},
      {"overlap", Object{{"match", true}}},
      {"findings",
       Array{Object{{"type", "macro_size_changed"}},
             Object{{"type", "pin_changed"},
                    {"pin", "b"},
                    {"reference", Object{{"direction", "INPUT"}}},
                    {"compare", Object{{"direction", "OUTPUT"}}},
                    {"fields", Array{"direction", "geometry"}}},
             Object{{"type", "pin_missing_from_compare"}, {"pin", "a"}},
             Object{{"type", "pin_missing_from_reference"}, {"pin", "c"}}}}};
  view.setReport(report);
  if (counts() != "1,1,1,1" || !hasText("4 findings") ||
      !hasText("3 pin mismatches") || !hasText("Macro size: Mismatch") ||
      !hasText("Overlap: Match")) {
    std::cerr << "Incorrect mixed comparison counts or checks\n";
    return 1;
  }
  auto changed = table->topLevelItem(1)->child(0);
  if (!changed || changed->text(3) != "direction, geometry")
    return 1;
  auto search = view.findChild<QLineEdit *>();
  search->setText("geometry");
  if (table->topLevelItem(1)->isHidden() || !table->topLevelItem(2)->isHidden() ||
      changed->text(4) != "INPUT" || changed->text(5) != "OUTPUT")
    return 1;
  table->setCurrentItem(changed);
  auto details = view.findChild<QPlainTextEdit *>()->toPlainText();
  if (!details.contains("INPUT") || !details.contains("OUTPUT"))
    return 1;
  search->clear();
  table->itemActivated(changed, 0);
  if (selected != "b")
    return 1;
  report["size"] = Object{{"match", true}};
  report["findings"] = Array{};
  report["status"] = "PASS";
  view.setReport(report);
  if (counts() != "0,0,0,0" || !hasText("PASS") || !hasText("0 pin mismatches"))
    return 1;
  report["size"] = report["overlap"] = QJsonValue();
  report["status"] = "FAIL";
  report["findings"] = Array{Object{{"type", "macro_missing_from_compare"}}};
  view.setReport(report);
  if (counts() != "1,—,—,—" || !hasText("Pins not compared") ||
      !hasText("Overlap: Not compared"))
    return 1;
  view.clear();
  return table->topLevelItemCount() == 0 && hasText("No comparison loaded") ? 0
                                                                            : 1;
}
