#pragma once
#include <QString>
#include <optional>
class QWidget;
namespace gc {
std::optional<QString> propertyDialog(QWidget *parent, const QString &block, bool isPin);
QString setPinProperty(QString block, QString field, QString value);
} // namespace gc
