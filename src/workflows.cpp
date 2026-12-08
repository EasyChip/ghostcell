#include "workflows.h"
#include <QtWidgets>

namespace gc {
void runWorkflow(QWidget *parent, bool compare, const QString &currentLef,
                 const std::function<void(QStringList)> &run) {
  QDialog dialog(parent);
  dialog.setWindowTitle(compare ? "Compare files" : "Generate abstracts");
  dialog.resize(610, 330);
  auto layout = new QVBoxLayout(&dialog);
  auto form = new QFormLayout;
  form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
  layout->addLayout(form);
  auto format = new QComboBox;
  format->addItems(compare ? QStringList{"LEF layout", "Liberty interface"}
                           : QStringList{"sky130", "gf180", "sg13g2", "Custom profile"});
  form->addRow(compare ? "Compare" : "PDK profile", format);
  auto field = [&](QString label, std::function<QString(QString)> browse) {
    auto row = new QWidget;
    auto line = new QHBoxLayout(row);
    line->setContentsMargins(0, 0, 0, 0);
    auto input = new QLineEdit;
    input->setAccessibleName(label);
    auto button = new QPushButton("Browse…");
    button->setAccessibleName("Browse for " + label);
    line->addWidget(input, 1);
    line->addWidget(button);
    form->addRow(label, row);
    QObject::connect(button, &QPushButton::clicked, &dialog, [input, browse] {
      auto path = browse(input->text());
      if (!path.isEmpty())
        input->setText(path);
    });
    return input;
  };
  auto designFile = [&](QString role, QString start) {
    auto filter = format->currentIndex() == 0 ? "LEF (*.lef *.lef.gz)" : "Liberty (*.lib *.lib.gz)";
    return QFileDialog::getOpenFileName(&dialog, role, start, QString(filter) + ";;All files (*)");
  };
  QLineEdit *reference = nullptr, *candidate = nullptr, *profile = nullptr, *tech = nullptr;
  QPlainTextEdit *sources = nullptr;
  if (compare) {
    reference =
        field("Reference file", [&](QString start) { return designFile("Reference file", start); });
    candidate = field("Candidate file", [&](QString start) {
      return designFile("Candidate file", start.isEmpty() ? reference->text() : start);
    });
    reference->setPlaceholderText("Baseline to compare against");
    candidate->setPlaceholderText("File to check against the reference");
    reference->setText(currentLef);
    QObject::connect(format, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [=] {
      reference->clear();
      candidate->clear();
    });
  } else {
    profile = field("Profile YAML", [&](QString start) {
      return QFileDialog::getOpenFileName(&dialog, "PDK profile", start, "YAML (*.yaml *.yml)");
    });
    auto profileRow = profile->parentWidget();
    auto profileLabel = form->labelForField(profileRow);
    auto toggle = [=](int index) {
      profileLabel->setVisible(index == 3);
      profileRow->setVisible(index == 3);
    };
    QObject::connect(format, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, toggle);
    toggle(0);
    sources = new QPlainTextEdit;
    sources->setAccessibleName("RTL sources");
    sources->setPlaceholderText("One SystemVerilog source path per line, in compilation order");
    sources->setMaximumHeight(85);
    auto add = new QPushButton("Add files…");
    auto sourceRow = new QHBoxLayout;
    sourceRow->addWidget(sources, 1);
    sourceRow->addWidget(add, 0, Qt::AlignTop);
    form->addRow("RTL sources", sourceRow);
    QObject::connect(add, &QPushButton::clicked, &dialog, [&, sources] {
      auto files = QFileDialog::getOpenFileNames(&dialog, "Add RTL sources", {},
                                                 "SystemVerilog (*.sv *.v);;All files (*)");
      if (!files.isEmpty())
        sources->appendPlainText(files.join('\n'));
    });
    tech = field("Technology LEF", [&](QString start) {
      return QFileDialog::getOpenFileName(&dialog, "Technology LEF", start,
                                          "Technology LEF (*.lef *.tlef);;All files (*)");
    });
  }
  auto name = new QLineEdit;
  name->setPlaceholderText(compare ? "Optional for a single matching macro or cell"
                                   : "Optional top module");
  form->addRow(compare ? "Macro or cell" : "Top module", name);
  auto directory = field("Output folder", [&](QString start) {
    return QFileDialog::getExistingDirectory(&dialog, "Output folder", start);
  });
  directory->setPlaceholderText(compare ? "Where to write the comparison report"
                                        : "Where to write the LEF and Liberty files");
  auto error = new QLabel;
  error->setObjectName("formError");
  error->setTextFormat(Qt::PlainText);
  error->setWordWrap(true);
  layout->addWidget(error);
  layout->addStretch();
  auto buttons = new QDialogButtonBox(QDialogButtonBox::Cancel);
  auto submit = buttons->addButton(compare ? "Compare files" : "Generate abstracts",
                                   QDialogButtonBox::AcceptRole);
  submit->setDefault(true);
  QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
  QObject::connect(submit, &QPushButton::clicked, &dialog, [&] {
    QStringList args;
    auto require = [&](QWidget *widget, const QString &value, QString message) {
      if (!value.trimmed().isEmpty())
        return true;
      error->setText(message);
      widget->setFocus();
      return false;
    };
    if (compare) {
      if (!require(reference, reference->text(), "Choose a reference file.") ||
          !require(candidate, candidate->text(), "Choose a candidate file."))
        return;
      args = QStringList{"compare", format->currentIndex() == 0 ? "lef" : "lib",
                         reference->text().trimmed(), candidate->text().trimmed()};
      if (!name->text().trimmed().isEmpty())
        args << (format->currentIndex() == 0 ? "--macro" : "--cell") << name->text().trimmed();
    } else {
      if (!require(sources, sources->toPlainText(), "Add at least one RTL source.") ||
          !require(tech, tech->text(), "Choose a technology LEF."))
        return;
      args = QStringList{"gen", "all", "--tech-lef", tech->text().trimmed()};
      for (const auto &file : sources->toPlainText().split('\n'))
        if (!file.trimmed().isEmpty())
          args << "--rtl" << file.trimmed();
      if (!name->text().trimmed().isEmpty())
        args << "--module" << name->text().trimmed();
      if (format->currentIndex() == 3) {
        if (!require(profile, profile->text(), "Choose a custom profile YAML file."))
          return;
        args << "--pdk-profile" << profile->text().trimmed();
      } else
        args << "--pdk" << format->currentText();
    }
    if (!require(directory, directory->text(), "Choose an output folder."))
      return;
    try {
      run(args << "--out-dir" << directory->text().trimmed());
      dialog.accept();
    } catch (const std::exception &e) {
      error->setText(QString::fromUtf8(e.what()));
    }
  });
  layout->addWidget(buttons);
  dialog.exec();
}
} // namespace gc
