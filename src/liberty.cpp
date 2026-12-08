#include "engine.h"
#include <QRegularExpression>
#include <QDir>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <cmath>

namespace gc {
namespace {
struct Group {
  QString kind;
  QStringList names;
  QMap<QString, QString> attrs;
  QList<Group> children;
};

// Read interface groups, skipping tables and timing arcs at their own brace depth.
class Reader {
public:
  Reader(const QString &text, QString cell) : module(std::move(cell)) {
    static const QRegularExpression lexer(
        R"lib(/\*[\s\S]*?\*/|//[^\n]*|\\\r?\n|"(?:\\.|[^"\\])*"|[{}():;,]|[^\s{}():;,"]+)lib");
    auto matches = lexer.globalMatch(text);
    while (matches.hasNext()) {
      auto word = matches.next().captured();
      if (!word.startsWith("/*") && !word.startsWith("//") && !word.endsWith('\n'))
        tokens.append(word);
    }
  }
  void read(Group &parent) {
    while (pos < tokens.size()) {
      QString key = tokens[pos++];
      if (key == "}") {
        if (parent.kind.isEmpty())
          throw Error("Unexpected Liberty closing brace");
        return;
      }
      if (key == ";")
        continue;
      if (take(":")) {
        QString value;
        while (pos < tokens.size() && tokens[pos] != ";" && tokens[pos] != "}")
          value += unquote(tokens[pos++]);
        take(";");
        parent.attrs[key] = value;
        continue;
      }
      if (!take("("))
        continue;
      QStringList args;
      QString arg;
      int depth = 1;
      while (pos < tokens.size() && depth) {
        auto token = tokens[pos++];
        if (token == "(")
          ++depth;
        if (token == ")" && --depth == 0)
          break;
        if (token == "," && depth == 1) {
          args << arg;
          arg.clear();
        } else
          arg += unquote(token);
      }
      if (depth)
        throw Error("Unclosed Liberty argument list");
      if (!arg.isEmpty())
        args << arg;
      if (!take("{"))
        continue;
      if (parent.kind == "cell" && key == "bundle")
        throw Error("Unsupported Liberty interface group: bundle");
      if (key == "library" || key == "type" ||
          (key == "cell" && (module.isEmpty() || args.value(0) == module)) || key == "pin" ||
          key == "pg_pin" || key == "bus") {
        Group child{key, args, {}, {}};
        read(child);
        parent.children.append(std::move(child));
      } else {
        int braces = 1;
        while (pos < tokens.size() && braces) {
          const auto &word = tokens[pos++];
          if (word == "{")
            ++braces;
          if (word == "}")
            --braces;
        }
      }
    }
    if (!parent.kind.isEmpty())
      throw Error("Unclosed Liberty group " + parent.kind);
  }

private:
  QString module;
  QStringList tokens;
  int pos = 0;
  static QString unquote(QString s) {
    return s.startsWith('"') && s.endsWith('"') ? s.mid(1, s.size() - 2) : s;
  }
  bool take(const QString &s) {
    if (pos >= tokens.size() || tokens[pos] != s)
      return false;
    ++pos;
    return true;
  }
};
QStringList bits(QString name, int first, int last) {
  QStringList names;
  for (int bit = first;; bit += first < last ? 1 : -1) {
    names << name + "[" + QString::number(bit) + "]";
    if (bit == last)
      break;
  }
  return names;
}
QStringList expand(QString name) {
  static const QRegularExpression range(R"(^(.+)\[(-?\d+):(-?\d+)\]$)");
  auto m = range.match(name);
  if (!m.hasMatch())
    return {name};
  return bits(m.captured(1), m.captured(2).toInt(), m.captured(3).toInt());
}
} // namespace

LibertyInterface libertyInterface(const QString &text, const QString &module) {
  Group root;
  Reader reader(text, module);
  reader.read(root);
  for (const auto &lib : root.children) {
    QMap<QString, Group> types;
    for (const auto &g : lib.children)
      if (g.kind == "type")
        types.insert(g.names.value(0), g);
    int cells = 0;
    for (const auto &g : lib.children)
      if (g.kind == "cell")
        ++cells;
    if (module.isEmpty() && cells > 1)
      throw Error("Select a Liberty cell with --cell NAME");
    for (const auto &cell : lib.children) {
      if (cell.kind != "cell" || (!module.isEmpty() && cell.names.value(0) != module))
        continue;
      LibertyInterface result;
      result.cell = cell.names.value(0);
      result.voltage = lib.attrs.value("nom_voltage");
      auto add = [&](QString n, QString dir) {
        if (result.pins.contains(n) || result.supplies.contains(n))
          throw Error("Duplicate Liberty pin " + n);
        result.pins[n] = dir;
      };
      for (const auto &g : cell.children) {
        auto dir = g.attrs.value("direction");
        if (g.kind == "pg_pin") {
          for (const auto &n : g.names) {
            if (result.pins.contains(n) || result.supplies.contains(n))
              throw Error("Duplicate Liberty pin " + n);
            result.supplies[n] = g.attrs.value("pg_type");
          }
        } else if (g.kind == "pin") {
          for (const auto &n : g.names)
            for (const auto &bit : expand(n))
              add(bit, dir);
        } else if (g.kind == "bus") {
          QMap<QString, QString> members;
          auto t = types.constFind(g.attrs.value("bus_type"));
          if (t != types.constEnd()) {
            auto attrs = t->attrs;
            bool ok;
            int width = attrs.value("bit_width").toInt(&ok);
            int first =
                attrs
                    .value("bit_from",
                           attrs.value("downto") == "true" ? QString::number(width - 1) : "0")
                    .toInt();
            int last =
                attrs
                    .value("bit_to",
                           QString::number(first + (attrs.value("downto") == "true" ? -1 : 1) *
                                                       (qint64(width) - 1)))
                    .toInt();
            if (!ok || width <= 0 || std::abs(qint64(first) - last) + 1 != width)
              throw Error("Invalid Liberty bus type " + t.key());
            for (const auto &bit : bits(g.names.value(0), first, last))
              members[bit] = dir;
          } else if (g.attrs.contains("bus_type"))
            throw Error("Unknown Liberty bus type " + g.attrs.value("bus_type"));
          QMap<QString, QString> overrides;
          for (const auto &p : g.children)
            for (const auto &n : p.names)
              for (const auto &bit : expand(n)) {
                if (t != types.constEnd() && !members.contains(bit))
                  throw Error("Invalid Liberty bus member " + bit);
                auto inherited = members.value(bit, dir);
                auto direction = p.attrs.value("direction", inherited);
                if (overrides.contains(bit) && overrides[bit] != direction)
                  throw Error("Conflicting directions for Liberty pin " + bit);
                if (p.attrs.contains("direction"))
                  overrides.insert(bit, direction);
                members[bit] = direction;
              }
          if (members.isEmpty())
            throw Error("Missing Liberty bus members on " + g.names.value(0));
          for (auto i = members.begin(); i != members.end(); ++i)
            add(i.key(), i.value());
        }
      }
      return result;
    }
  }
  throw Error("Missing Liberty cell " + module);
}
Result compareLiberty(const Options &o) {
  auto left = absolute(o.positional[0]), right = absolute(o.positional[1]);
  auto a = libertyInterface(QString::fromUtf8(readBytes(left)), o.get("cell"));
  auto b = libertyInterface(QString::fromUtf8(readBytes(right)), o.get("cell"));
  if (a.cell != b.cell)
    throw Error("Liberty cell names differ: " + a.cell + " and " + b.cell);
  auto ports = [](const LibertyInterface &v) {
    Object result;
    for (auto i = v.pins.begin(); i != v.pins.end(); ++i)
      result[i.key()] = Object{{"direction", i.value()}};
    for (auto i = v.supplies.begin(); i != v.supplies.end(); ++i)
      result[i.key()] = Object{{"pg_type", i.value()}};
    return result;
  };
  auto ref = ports(a), cmp = ports(b);
  Array findings;
  auto add = [&](QString type, QString pin, Array fields, QJsonValue old, QJsonValue value) {
    findings.append(Object{
        {"type", type}, {"pin", pin}, {"fields", fields}, {"reference", old}, {"compare", value}});
  };
  bool av = false, bv = false;
  double va = a.voltage.toDouble(&av), vb = b.voltage.toDouble(&bv);
  if ((av && bv) ? va != vb : a.voltage != b.voltage)
    add("nominal_voltage_changed", "-", {"nom_voltage"}, a.voltage, b.voltage);
  auto names = ref.keys() + cmp.keys();
  names.removeDuplicates();
  names.sort();
  for (const auto &n : names) {
    if (!ref.contains(n))
      add("pin_missing_from_reference", n, {}, QJsonValue(), cmp.value(n));
    else if (!cmp.contains(n))
      add("pin_missing_from_compare", n, {}, ref.value(n), QJsonValue());
    else if (ref[n] != cmp[n]) {
      Array fields;
      for (QString k : {"direction", "pg_type"})
        if (ref[n].toObject().value(k) != cmp[n].toObject().value(k))
          fields.append(k);
      add("pin_changed", n, fields, ref[n], cmp[n]);
    }
  }
  QString status = findings.isEmpty() ? "PASS" : "FAIL";
  Object report{{"schema", "ghostcell-lib-interface-compare-v1"},
                {"status", status},
                {"macro", a.cell},
                {"generated_at", now()},
                {"reference_file", left},
                {"compare_file", right},
                {"pins", Object{{"reference", ref}, {"compare", cmp}}},
                {"findings", findings}};
  QTemporaryDir stage;
  if (!stage.isValid())
    throw Error("Cannot stage Liberty interface comparison");
  auto tmp = stage.filePath("report.json");
  auto path = QDir(o.get("out-dir", "out")).absoluteFilePath("lib_interface_result.json");
  writeBytes(tmp, QJsonDocument(report).toJson());
  publishFiles({{path, tmp}}, {}, o.get("project"), "compare-lib");
  return {"scope=liberty-interface cell=" + a.cell + " status=" + status +
              " findings=" + QString::number(findings.size()) + "\nresult_json=" + path + "\n",
          path, o.has("fail-on-difference") && !findings.isEmpty() ? 1 : 0};
}
} // namespace gc
