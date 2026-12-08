#include "editor.h"
#include <QtWidgets>
#include <iostream>

using namespace gc;

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  const QString pin = "  PIN ready\n    DIRECTION INPUT ;\n    USE SIGNAL ;\n"
                      "    PORT\n      LAYER met1 ;\n        RECT 0 0 2 1 ;\n"
                      "    END\n  END ready";
  const QString macro = "MACRO block\n  CLASS BLOCK ;\n  SIZE 10 BY 12 ;\n" + pin +
                        "\n  OBS\n    LAYER met2 ;\n      RECT 1 1 3 3 ;\n  END\nEND block";
  auto edit = [](const QString &block, bool isPin) {
    QTimer::singleShot(0, [isPin] {
      auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      auto form = dialog->findChild<QFormLayout *>();
      auto field = [&](int row) {
        return qobject_cast<QLineEdit *>(form->itemAt(row, QFormLayout::FieldRole)->widget());
      };
      if (isPin) {
        field(0)->setText("valid");
        field(1)->setText("OUTPUT");
      } else {
        field(1)->setText("20 BY 30");
      }
      auto rectangles = dialog->findChild<QTableWidget *>();
      rectangles->item(0, 3)->setText("4");
      dialog->accept();
    });
    return propertyDialog(nullptr, block, isPin).value();
  };
  const auto changedPin = edit(pin, true);
  const auto changedMacro = edit(macro, false);
  if (!changedPin.startsWith("  PIN valid\n") || !changedPin.endsWith("END valid") ||
      !changedPin.contains("DIRECTION OUTPUT ;") || !changedPin.contains("RECT 0 0 4 1 ;") ||
      !changedMacro.contains("SIZE 20 BY 30 ;") || !changedMacro.contains("RECT 1 1 4 3 ;") ||
      !changedMacro.contains(pin)) {
    std::cerr << "Property editor changed the wrong LEF fields\n";
    return 1;
  }
  return 0;
}
