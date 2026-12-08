#pragma once
#include "engine.h"
#include <QWidget>

class QLabel;
class QLineEdit;
class QPushButton;
class QPlainTextEdit;
class QTreeWidget;

namespace gc {
class ComparisonView final : public QWidget {
public:
  explicit ComparisonView(std::function<void(QString)> activateFinding);
  void setReport(const Object &report);
  void clear();

private:
  QLabel *summary_, *checks_, *empty_;
  QPushButton *locate_;
  QTreeWidget *table_;
  QLineEdit *search_;
  QPlainTextEdit *details_;
  Object report_;
  void filterRows();
};
} // namespace gc
