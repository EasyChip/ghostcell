#include "engine.h"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QPainterPath>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <limits>
#include <array>
#include <cmath>

namespace gc {
static QString number(double x) { return QString::number(x == 0 ? 0 : x, 'g', 16); }
// Retain coordinate digits in reports. Close but distinct rectangles must compare differently.
static QString decimal(QString token) {
  static const QRegularExpression syntax(
      R"(^([+-]?)([0-9]*)(?:\.([0-9]*))?(?:[eE]([+-]?[0-9]+))?$)");
  auto match = syntax.match(token);
  bool valid = false;
  token.toDouble(&valid);
  if (!valid || !match.hasMatch())
    throw Error("Invalid LEF coordinate: " + token);
  auto digits = match.captured(2) + match.captured(3);
  if (digits.isEmpty())
    throw Error("Empty LEF coordinate");
  if (std::all_of(digits.begin(), digits.end(), [](QChar c) { return c == '0'; }))
    return "0";
  int point = match.captured(2).size() + match.captured(4).toInt();
  if (point < 0) {
    digits.prepend(QString(-point, '0'));
    point = 0;
  }
  if (point > digits.size())
    digits.append(QString(point - digits.size(), '0'));
  auto integer = digits.left(point);
  int first = 0;
  while (first < integer.size() && integer[first] == '0')
    ++first;
  integer = integer.mid(first);
  if (integer.isEmpty())
    integer = "0";
  auto fraction = digits.mid(point);
  while (fraction.endsWith('0'))
    fraction.chop(1);
  return (match.captured(1) == "-" ? QString("-") : QString()) + integer +
         (fraction.isEmpty() ? QString() : "." + fraction);
}
static bool decimalLess(const QString &left, const QString &right) {
  bool negative = left.startsWith('-');
  if (negative != right.startsWith('-'))
    return negative;
  auto digits = [](const QString &s) {
    int point = s.indexOf('.');
    return point < 0 ? s.size() : point;
  };
  int a = digits(left), b = digits(right);
  if (a != b)
    return negative ? a > b : a < b;
  return negative ? left > right : left < right;
}
static Array rectangle(const QStringList &words) {
  if (words.size() != 5)
    return {};
  auto x1 = decimal(words[1]), y1 = decimal(words[2]), x2 = decimal(words[3]),
       y2 = decimal(words[4]);
  if (decimalLess(x2, x1))
    x1.swap(x2);
  if (decimalLess(y2, y1))
    y1.swap(y2);
  return {x1, y1, x2, y2};
}
// Split rectilinear polygons into horizontal strips. Coordinate strings stay exact
// and the resulting rectangles can also be used by rectangle-only ECO consumers.
static Array geometry(QStringList words, QString layer) {
  Array result;
  auto add = [&](const Array &rect) { result.append(Object{{"layer", layer}, {"rect", rect}}); };
  if (words.front() == "RECT") {
    auto r = rectangle(words);
    if (r.isEmpty())
      throw Error("Invalid or unsupported RECT on " + layer);
    add(r);
    return result;
  }
  if (words.size() < 7 || words.size() % 2 == 0)
    throw Error("Invalid POLYGON on " + layer);
  using Point = QPair<QString, QString>;
  QVector<Point> points;
  QStringList xs, ys;
  for (int i = 1; i < words.size(); i += 2) {
    Point p{decimal(words[i]), decimal(words[i + 1])};
    if (points.isEmpty() || points.last() != p)
      points.append(p);
    xs << p.first;
    ys << p.second;
  }
  if (points.first() == points.last())
    points.removeLast();
  if (points.size() < 3)
    throw Error("Degenerate POLYGON on " + layer);
  std::sort(ys.begin(), ys.end(), decimalLess);
  ys.removeDuplicates();
  bool orthogonal = true;
  for (int i = 0; i < points.size(); ++i) {
    auto p = points[i], q = points[(i + 1) % points.size()];
    if (p.first != q.first && p.second != q.second)
      orthogonal = false;
  }
  if (!orthogonal) {
    // Canonicalize winding and starting vertex for shape comparisons.
    std::rotate(points.begin(), std::min_element(points.begin(), points.end()), points.end());
    if (points.last() < points[1])
      std::reverse(points.begin() + 1, points.end());
    Array vertices;
    for (auto p : points)
      vertices.append(Array{p.first, p.second});
    auto bounds = std::minmax_element(xs.begin(), xs.end(), decimalLess);
    result.append(Object{{"layer", layer},
                         {"polygon", vertices},
                         {"rect", Array{*bounds.first, ys.first(), *bounds.second, ys.last()}}});
    return result;
  }
  for (int band = 1; band < ys.size(); ++band) {
    QStringList crossings;
    for (int i = 0; i < points.size(); ++i) {
      auto p = points[i], q = points[(i + 1) % points.size()];
      if (p.first != q.first)
        continue;
      if (decimalLess(q.second, p.second))
        std::swap(p, q);
      if (!decimalLess(ys[band - 1], p.second) && !decimalLess(q.second, ys[band]))
        crossings << p.first;
    }
    if (crossings.size() % 2)
      throw Error("Invalid POLYGON on " + layer);
    std::sort(crossings.begin(), crossings.end(), decimalLess);
    for (int i = 0; i < crossings.size(); i += 2)
      if (crossings[i] != crossings[i + 1])
        add({crossings[i], ys[band - 1], crossings[i + 1], ys[band]});
  }
  if (result.isEmpty())
    throw Error("Empty POLYGON on " + layer);
  return result;
}
Object parseLef(QString text, bool includeObstructions) {
  int offset = 0;
  auto next = [&]() -> QStringRef {
    while (offset < text.size()) {
      auto c = text.at(offset);
      if (c.isSpace()) {
        ++offset;
        continue;
      }
      if (c == '#') {
        int end = text.indexOf('\n', offset);
        offset = end < 0 ? text.size() : end + 1;
        continue;
      }
      int start = offset++;
      if (c == '"') {
        while (offset < text.size()) {
          auto ch = text.at(offset++);
          if (ch == '"')
            break;
          if (ch == '\\' && offset < text.size())
            ++offset;
        }
      } else if (c != ';') {
        while (offset < text.size()) {
          auto ch = text.at(offset);
          if (ch.isSpace() || ch == ';' || ch == '#' || ch == '"')
            break;
          ++offset;
        }
      }
      return text.midRef(start, offset - start);
    }
    return {};
  };
  auto token = next();
  auto pop = [&]() {
    auto current = token.toString();
    token = next();
    return current;
  };
  auto name = [](QString word) {
    if (word.startsWith('"') && word.endsWith('"'))
      return word.mid(1, word.size() - 2).replace("\\\"", "\"");
    return word;
  };
  Object macros, macro, pins, pin;
  Array geom, overlap, obstructions;
  QString macroName, pinName, layer;
  bool port = false, obs = false;
  while (!token.isEmpty()) {
    const QString key = pop().toUpper();
    if (macroName.isEmpty()) {
      if (key == "PROPERTYDEFINITIONS") {
        while (!token.isEmpty()) {
          if (pop().compare("END", Qt::CaseInsensitive) == 0 &&
              token.compare(QStringLiteral("PROPERTYDEFINITIONS"), Qt::CaseInsensitive) == 0) {
            pop();
            break;
          }
        }
        continue;
      }
      if (key == "MACRO" && !token.isEmpty()) {
        macroName = name(pop());
        macro = {};
        pins = {};
        overlap = {};
        obstructions = {};
        layer.clear();
        obs = port = false;
      }
      continue;
    }
    if (key == ";")
      continue;
    if (key == "PIN" && pinName.isEmpty() && !obs) {
      pinName = name(pop());
      pin = Object{{"direction", "INPUT"}, {"use", "SIGNAL"}};
      geom = {};
      layer.clear();
      continue;
    }
    if (key == "PORT" || key == "OBS") {
      port = key == "PORT";
      obs = key == "OBS";
      layer.clear();
      continue;
    }
    if (key == "END") {
      if (port || obs) {
        port = obs = false;
      } else if (!pinName.isEmpty() && name(token.toString()) == pinName) {
        pop();
        pin["geometry"] = geom;
        if (pins.contains(pinName))
          throw Error("Duplicate LEF pin " + pinName);
        pins[pinName] = pin;
        pinName.clear();
      } else if (name(token.toString()) == macroName) {
        pop();
        macro["pins"] = pins;
        macro["obstructions"] = obstructions;
        macro["overlap"] = overlap;
        macros[macroName] = macro;
        macroName.clear();
      }
      layer.clear();
      continue;
    }
    bool skipGeometry = obs && !includeObstructions &&
                        layer.compare("OVERLAP", Qt::CaseInsensitive) != 0 &&
                        (key == "RECT" || key == "POLYGON");
    QStringList w{key};
    while (!token.isEmpty() && token != ";") {
      if (skipGeometry)
        token = next();
      else
        w << pop();
    }
    if (token.isEmpty())
      break;
    pop();
    if (skipGeometry)
      continue;
    if (key == "SIZE" && w.size() == 4)
      macro["size"] = Array{decimal(w[1]), decimal(w[3])};
    else if (!pinName.isEmpty() && (key == "USE" || key == "DIRECTION"))
      pin[key.toLower()] = w.mid(1).join(' ').toUpper();
    else if (key == "LAYER")
      layer = name(w.value(1));
    else if (key == "RECT" || key == "POLYGON") {
      for (auto shape : geometry(w, layer)) {
        if (!pinName.isEmpty())
          geom.append(shape);
        else {
          if (obs)
            obstructions.append(shape);
          if (layer.compare("OVERLAP", Qt::CaseInsensitive) == 0) {
            if (shape.toObject().contains("polygon"))
              throw Error("Non-rectilinear OVERLAP polygon is unsupported");
            overlap.append(shape.toObject()["rect"]);
          }
        }
      }
    }
  }
  return macros;
}
static double coord(const Array &r, int i) { return r.at(i).toString().toDouble(); }
static bool equalCoverage(const Array &left, const Array &right) {
  // Use sorted coordinate ranks so polygon clipping has integral input even for sub-grid
  // differences.
  auto ranks = [&](int axis) {
    QStringList positions;
    for (const auto &rects : {left, right})
      for (auto item : rects) {
        auto r = item.toArray();
        positions << r[axis].toString() << r[axis + 2].toString();
      }
    positions.removeDuplicates();
    std::sort(positions.begin(), positions.end(), decimalLess);
    QMap<QString, int> indices;
    for (int i = 0; i < positions.size(); ++i)
      indices.insert(positions[i], i);
    return indices;
  };
  const auto xs = ranks(0), ys = ranks(1);
  auto region = [&](const Array &rects) {
    QPainterPath path;
    path.setFillRule(Qt::WindingFill);
    for (auto item : rects) {
      auto r = item.toArray();
      path.addRect(QRectF(QPointF(xs[r[0].toString()], ys[r[1].toString()]),
                          QPointF(xs[r[2].toString()], ys[r[3].toString()])));
    }
    return path;
  };
  auto a = region(left), b = region(right);
  return (a - b).isEmpty() && (b - a).isEmpty();
}
static Object statistics(Object p) {
  double area = 0, x = 0, y = 0;
  QStringList layers;
  auto geoms = p["geometry"].toArray();
  for (auto item : geoms) {
    auto g = item.toObject();
    auto r = g["rect"].toArray();
    layers << g["layer"].toString();
    auto a = (coord(r, 2) - coord(r, 0)) * (coord(r, 3) - coord(r, 1));
    double cx = (coord(r, 0) + coord(r, 2)) / 2, cy = (coord(r, 1) + coord(r, 3)) / 2;
    auto vertices = g["polygon"].toArray();
    if (!vertices.isEmpty()) {
      double twiceArea = 0, mx = 0, my = 0;
      for (int i = 0; i < vertices.size(); ++i) {
        auto p = vertices[i].toArray(), q = vertices[(i + 1) % vertices.size()].toArray();
        double cross = coord(p, 0) * coord(q, 1) - coord(q, 0) * coord(p, 1);
        twiceArea += cross;
        mx += (coord(p, 0) + coord(q, 0)) * cross;
        my += (coord(p, 1) + coord(q, 1)) * cross;
      }
      if (twiceArea) {
        cx = mx / (3 * twiceArea);
        cy = my / (3 * twiceArea);
      }
      a = std::abs(twiceArea) / 2;
    }
    area += a;
    x += a * cx;
    y += a * cy;
  }
  layers.removeDuplicates();
  layers.sort();
  return {{"rect_count", geoms.size()},
          {"layers", Array::fromStringList(layers)},
          {"area", number(area)},
          {"center", area ? QJsonValue(Array{number(x / area), number(y / area)}) : QJsonValue()}};
}
static QStringList shapeKeys(Object p) {
  QStringList keys;
  for (auto g : p["geometry"].toArray())
    keys << json(g.toObject());
  keys.sort();
  return keys;
}
static Object signalPins(Object pins, bool include) {
  if (include)
    return pins;
  for (auto n : pins.keys()) {
    auto use = pins[n].toObject()["use"].toString();
    if (use == "POWER" || use == "GROUND")
      pins.remove(n);
  }
  return pins;
}
static QString fixed(double x) { return QString::number(x, 'f', 4); }
static QString side(const Array &r, double width, double height) {
  std::array<double, 4> d{std::abs(coord(r, 0)), std::abs(width - coord(r, 2)),
                          std::abs(coord(r, 1)), std::abs(height - coord(r, 3))};
  QStringList names{"W", "E", "S", "N"};
  double tol = std::max(width, height) * 1e-6;
  for (int i = 0; i < 4; i++)
    if (d[i] <= tol)
      return names[i];
  double dx = coord(r, 2) - coord(r, 0), dy = coord(r, 3) - coord(r, 1);
  int begin = dy > dx + tol ? 2 : 0, end = dx > dy + tol ? 2 : 4;
  return names[std::min_element(d.begin() + begin, d.begin() + end) - d.begin()];
}
static QString eco(QString name, Object pins, Array size, Array findings, const Options &o,
                   QString &warning) {
  if (size.size() != 2)
    return {};
  QStringList lines;
  QMap<QString, int> ids;
  QMap<int, QString> names;
  for (const auto &entry : o.values.value("eco-layer")) {
    auto parts = entry.split('=');
    bool ok = false;
    int id = parts.value(1).toInt(&ok);
    if (parts.size() != 2 || parts[0].isEmpty() || !ok || id < 0 || names.contains(id) ||
        ids.contains(parts[0]))
      throw Error("Expected a unique --eco-layer NAME=ID mapping");
    ids.insert(parts[0], id);
    names.insert(id, parts[0]);
  }
  auto resolve = [&](QString layer) {
    if (ids.contains(layer))
      return ids.value(layer);
    static const QRegularExpression numbered("^(?:met(?:al)?|m)([0-9]+)$",
                                             QRegularExpression::CaseInsensitiveOption);
    auto m = numbered.match(layer);
    bool ok = false;
    auto n = m.captured(1).toLongLong(&ok);
    if (!ok || n >= std::numeric_limits<int>::max() || names.contains(int(n + 1))) {
      warning = "ECO omitted: provide --eco-layer " + layer + "=ID for its routing layer";
      return -1;
    }
    ids.insert(layer, int(n + 1));
    names.insert(int(n + 1), layer);
    return int(n + 1);
  };
  for (auto item : findings) {
    auto f = item.toObject();
    auto fields = f["fields"].toArray();
    if (f["type"] != "pin_changed" || (!fields.contains("geometry") && !fields.contains("layers")))
      continue;
    auto n = f["pin"].toString();
    auto geo = pins[n].toObject()["geometry"].toArray();
    if (geo.isEmpty())
      continue;
    auto g = geo.first().toObject();
    for (auto item : geo) {
      auto shape = item.toObject();
      if (shape.contains("polygon")) {
        warning = "ECO omitted: rectangular PinBox records cannot represent polygon on pin " + n;
        return {};
      }
      if (resolve(shape["layer"].toString()) < 0)
        return {};
    }
    auto r = g["rect"].toArray();
    QString s = side(r, coord(size, 0), coord(size, 1));
    bool horizontal = s == "W" || s == "E";
    double dx = coord(r, 2) - coord(r, 0), dy = coord(r, 3) - coord(r, 1);
    lines << QStringList{"IOPin:",
                         n,
                         fixed((coord(r, 0) + coord(r, 2)) / 2),
                         fixed((coord(r, 1) + coord(r, 3)) / 2),
                         s,
                         QString::number(ids.value(g["layer"].toString())),
                         fixed(horizontal ? dy : dx),
                         fixed(horizontal ? dx : dy),
                         "fixed",
                         QString::number(geo.size())}
                 .join(' ');
    for (auto shape : geo) {
      auto box = shape.toObject();
      QStringList row{"  PinBox:"};
      for (auto v : box["rect"].toArray())
        row << fixed(v.toString().toDouble());
      row << "-lyr" << QString::number(ids.value(box["layer"].toString()));
      lines << row.join(' ');
    }
  }
  return lines.isEmpty() ? QString()
                         : "# Generated by ghostcell compare lef on " + now() +
                               "\nDesignPins: " + name + "\n" + lines.join('\n') + "\n";
}
Result compare(const Options &o) {
  auto left = absolute(o.positional[0]), right = absolute(o.positional[1]);
  Object a = parseLef(QString::fromUtf8(readBytes(left)), false),
         b = parseLef(QString::fromUtf8(readBytes(right)), false);
  if (a.isEmpty() || b.isEmpty())
    throw Error("No MACRO found in input LEF");
  QString name = o.get("macro");
  if (name.isEmpty()) {
    QStringList common;
    for (auto n : a.keys())
      if (b.contains(n))
        common << n;
    if (common.size() != 1)
      throw Error("Ambiguous macro: pass --macro to select one");
    name = common.first();
  }
  Array findings;
  auto finding = [&](QString type, QString pin = "-", Array fields = {}, QJsonValue ref = {},
                     QJsonValue cmp = {}) {
    findings.append(Object{
        {"type", type}, {"pin", pin}, {"fields", fields}, {"reference", ref}, {"compare", cmp}});
  };
  auto l = a.value(name).toObject(), r = b.value(name).toObject();
  bool inc = o.has("include-power");
  Object lp = l["pins"].toObject(), rp = r["pins"].toObject();
  Object report{{"schema", "ghostcell-lef-compare-v1"},
                {"macro", name},
                {"generated_at", now()},
                {"reference_file", left},
                {"compare_file", right},
                {"include_power", inc},
                {"size", QJsonValue()},
                {"overlap", QJsonValue()}};
  if (l.isEmpty())
    finding("macro_missing_from_reference");
  if (r.isEmpty())
    finding("macro_missing_from_compare");
  if (!l.isEmpty() && !r.isEmpty()) {
    for (QString field : {"size", "overlap"}) {
      auto x = l.value(field), y = r.value(field);
      if (x.isUndefined())
        x = QJsonValue();
      if (y.isUndefined())
        y = QJsonValue();
      bool same = x == y;
      if (field == "overlap" && !same) {
        same = equalCoverage(x.toArray(), y.toArray());
      }
      if (!same)
        finding(field == "size" ? "macro_size_changed" : "layer_overlap_changed", "-", {}, x, y);
      report[field] = Object{{"reference", x}, {"compare", y}, {"match", same}};
    }
    lp = signalPins(lp, inc);
    rp = signalPins(rp, inc);
    for (auto n : lp.keys())
      if (!rp.contains(n))
        finding("pin_missing_from_compare", n, {}, statistics(lp[n].toObject()));
    for (auto n : rp.keys())
      if (!lp.contains(n))
        finding("pin_missing_from_reference", n, {}, {}, statistics(rp[n].toObject()));
    for (auto n : lp.keys())
      if (rp.contains(n)) {
        auto x = lp[n].toObject(), y = rp[n].toObject();
        auto xs = statistics(x), ys = statistics(y);
        Array fields;
        for (QString k : {"direction", "use"})
          if (x[k] != y[k])
            fields.append(k);
        if (xs["layers"] != ys["layers"])
          fields.append("layers");
        if (shapeKeys(x) != shapeKeys(y))
          fields.append("geometry");
        if (!fields.isEmpty()) {
          x.remove("geometry");
          y.remove("geometry");
          x["stats"] = xs;
          y["stats"] = ys;
          finding("pin_changed", n, fields, x, y);
        }
      }
  }
  report["pins"] = Object{{"reference", lp}, {"compare", rp}};
  report["findings"] = findings;
  report["status"] = findings.isEmpty() ? "PASS" : "FAIL";
  QDir dir(o.get("out-dir", "out"));
  auto path = dir.absoluteFilePath("compare_result.json");
  QTemporaryDir stage;
  if (!stage.isValid())
    throw Error("Cannot stage comparison outputs");
  QMap<QString, QString> files{{path, stage.filePath("report.json")}};
  QStringList remove;
  QString warning;
  auto changes = eco(name, lp, l["size"].toArray(), findings, o, warning);
  if (QFileInfo(name).fileName() != name)
    throw Error("Macro name cannot be used as a filename");
  auto p = dir.absoluteFilePath(name + ".ptn.pin");
  if (!changes.isEmpty()) {
    files[p] = stage.filePath("eco.pin");
    writeBytes(files[p], changes.toUtf8());
  } else
    remove << p;
  writeBytes(files[path], QJsonDocument(report).toJson());
  publishFiles(files, remove, o.get("project"), "compare-lef");
  QString summary = "macro=" + name + " status=" + report["status"].toString() +
                    "\nreference=" + left + "\ncompare=" + right +
                    "\nfindings=" + QString::number(findings.size()) + "\n";
  for (auto item : findings) {
    auto f = item.toObject();
    QStringList fields;
    for (auto v : f["fields"].toArray())
      fields << v.toString();
    summary += "  [" + f["type"].toString() + "] pin=" + f["pin"].toString() +
               (fields.isEmpty() ? QString() : " fields=" + fields.join(',')) + "\n";
  }
  summary += "result_json=" + path + "\n";
  if (!warning.isEmpty())
    summary += "warning=" + warning + "\n";
  if (!changes.isEmpty())
    summary += "eco=" + p + "\n";
  return {summary, path, o.has("fail-on-difference") && !findings.isEmpty() ? 1 : 0};
}
} // namespace gc
