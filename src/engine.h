#pragma once
#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QStringList>
#include <functional>
#include <stdexcept>

namespace gc {
using Object = QJsonObject;
using Array = QJsonArray;
struct Error : std::runtime_error {
  explicit Error(const QString &s) : std::runtime_error(s.toStdString()) {}
};
struct Options {
  QStringList positional;
  QMap<QString, QStringList> values;
  QString get(QString key, QString fallback = {}) const {
    return values.value(key).value(0, fallback);
  }
  bool has(QString key) const { return values.contains(key); }
  QString require(QString key) const;
};
struct Result {
  QString output;
  QString document;
  int code = 0;
};
QString absolute(QString path);
QByteArray readBytes(QString path);
void writeBytes(QString path, const QByteArray &bytes);
QByteArray gzipBytes(const QByteArray &data);
QString fileDigest(QString path);
QString digest(const QByteArray &bytes);
QString now();
QString json(Object o);
QString runTool(QString program, QStringList args);
QString klayoutTool();
void checkLayout(QString file, QString tech = {}, QStringList expectedPins = {});
Object parseLef(QString text, bool includeObstructions = true);
inline constexpr int largeLefBytes = 2 * 1024 * 1024;
Object readDocument(QString file, Object *parsed = nullptr);
Object saveDocument(QString path, QByteArray data, QString expected, bool create,
                    QString project = {});
Result compare(const Options &args);
Result compareLiberty(const Options &args);
Result generate(const QString &kind, const Options &args);
Result dispatch(QStringList args);
void publishFiles(const QMap<QString, QString> &staged, QStringList remove, QString project,
                  QString operation, QString expected = {}, bool create = false);
struct LibertyInterface {
  QMap<QString, QString> pins, supplies;
  QString cell, voltage;
};
LibertyInterface libertyInterface(const QString &text, const QString &module);
struct Pin {
  QString name, parent, direction;
};
struct Interface {
  QString module;
  QList<Pin> pins;
  int ports = 0;
};
Interface elaborate(QStringList files, QString module);
} // namespace gc
