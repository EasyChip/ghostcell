#include "workflows.h"
#include <QtWidgets>
#include <iostream>

int main(int argc, char **argv) {
  QApplication app(argc, argv);
  for (bool compare : {true, false}) {
    QStringList received;
    bool passed = false;
    QTimer::singleShot(0, [&] {
      auto dialog = qobject_cast<QDialog *>(QApplication::activeModalWidget());
      if (!dialog)
        return;
      auto buttons = dialog->findChild<QDialogButtonBox *>();
      QPushButton *submit = nullptr;
      for (auto button : buttons->buttons())
        if (buttons->buttonRole(button) == QDialogButtonBox::AcceptRole)
          submit = qobject_cast<QPushButton *>(button);
      if (!submit) {
        dialog->reject();
        return;
      }
      submit->click();
      if (dialog->findChild<QLabel *>("formError")->text().isEmpty()) {
        dialog->reject();
        return;
      }
      auto set = [&](QString label, QString value) {
        for (auto field : dialog->findChildren<QLineEdit *>())
          if (field->accessibleName() == label)
            field->setText(value);
      };
      if (compare) {
        dialog->findChild<QComboBox *>()->setCurrentIndex(1);
        set("Reference file", "baseline.lib");
        set("Candidate file", "revised.lib");
      } else {
        dialog->findChild<QComboBox *>()->setCurrentIndex(3);
        set("Profile YAML", "custom.yaml");
        set("Technology LEF", "process.lef");
        dialog->findChild<QPlainTextEdit *>()->setPlainText("first file.sv\nsecond.sv");
      }
      set("Output folder", "output");
      submit->click();
      if (!dialog->isVisible() || dialog->findChild<QLabel *>("formError")->text() != "Try again") {
        dialog->reject();
        return;
      }
      submit->click();
      passed = true;
    });
    bool first = true;
    gc::runWorkflow(nullptr, compare, "design.lef", [&](QStringList args) {
      if (first) {
        first = false;
        throw std::runtime_error("Try again");
      }
      received = args;
    });
    auto expected =
        compare
            ? QStringList{"compare", "lib", "baseline.lib", "revised.lib"}
            : QStringList{"gen",           "all",   "--tech-lef", "process.lef",   "--rtl",
                          "first file.sv", "--rtl", "second.sv",  "--pdk-profile", "custom.yaml"};
    if (!passed || received != (expected << "--out-dir" << "output")) {
      std::cerr << "Workflow form failed\n";
      return 1;
    }
  }
}
