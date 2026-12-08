#pragma once
#include <QStringList>
#include <functional>

class QWidget;
namespace gc {
void runWorkflow(QWidget *parent, bool compare, const QString &currentLef,
                 const std::function<void(QStringList)> &run);
}
