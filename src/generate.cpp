#include "engine.h"
#include <QDir>
#include <QCollator>
#include <array>
#include <QJsonDocument>
#include <QSet>
#include <QFileInfo>
#include <QPainterPath>
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTextStream>
#include <cmath>
#include <fnmatch.h>
#include <optional>
#include <yaml-cpp/yaml.h>
#include <zlib.h>

namespace gc {
using Re = QRegularExpression;
struct Layer {
  QString name, direction;
  double pitch, width;
};
struct Technology {
  QString name;
  double grid, voltage;
  Layer vertical, horizontal, io, power;
  QStringList obs;
  QSet<QString> knownLayers;
  QMap<QString, Layer> routing;
};
struct Supply {
  QString name, type;
  double voltage;
};
struct Rule {
  QStringList patterns;
  QString power, ground;
};
struct Supplies {
  QList<Supply> rails;
  QList<Rule> rules;
};
static QString str(YAML::Node n) { return QString::fromStdString(n.as<std::string>()); }
static QStringList list(YAML::Node n) {
  QStringList out;
  if (n.IsScalar())
    out << str(n);
  else
    for (auto item : n)
      out << str(item);
  return out;
}
static Technology technology(const Options &o) {
  if (o.has("pdk") == o.has("pdk-profile"))
    throw Error("Select one of --pdk and --pdk-profile");
  QString path = o.get("pdk-profile");
  if (o.has("pdk")) {
    auto name = o.get("pdk");
    if (name != "gf180" && name != "sky130" && name != "sg13g2")
      throw Error("Unknown PDK " + name);
    path = ":/profiles/" + name + ".yaml";
  }
  auto p = YAML::Load(readBytes(path).toStdString());
  Technology t{};
  t.name = str(p["name"]);
  t.grid = p["manufacturing_grid"].as<double>();
  t.voltage = p["nominal_voltage"].as<double>();
  if (!std::isfinite(t.grid) || t.grid <= 0 || !std::isfinite(t.voltage))
    throw Error("Invalid grid or nominal voltage");
  auto text = QString::fromUtf8(readBytes(o.require("tech-lef")));
  text.replace(Re(R"re("(?:\\.|[^"\\])*"|#[^\n]*)re"), " ");
  Re declaration(R"((?:^|\s)LAYER\s+([^\s;]+)\s+TYPE\s+\w+\s*;)", Re::CaseInsensitiveOption);
  auto declarations = declaration.globalMatch(text);
  while (declarations.hasNext())
    t.knownLayers.insert(declarations.next().captured(1));
  Re block(R"((?:^|\s)LAYER\s+([^\s;]+)\s+TYPE\s+ROUTING\s*;(.*?)\sEND\s+\1(?=\s|$))",
           Re::CaseInsensitiveOption | Re::DotMatchesEverythingOption);
  QList<Layer> layers;
  auto it = block.globalMatch(text);
  while (it.hasNext()) {
    auto m = it.next();
    QMap<QString, QStringList> fields;
    for (auto statement : m.captured(2).split(';')) {
      auto words = statement.simplified().split(' ', Qt::SkipEmptyParts);
      if (!words.isEmpty()) {
        auto k = words.takeFirst().toUpper();
        fields[k] = words;
      }
    }
    auto d = fields["DIRECTION"].value(0).toUpper();
    auto pitch = fields["PITCH"];
    if (pitch.isEmpty() || (d != "HORIZONTAL" && d != "VERTICAL"))
      continue;
    Layer l{m.captured(1), d, (d == "HORIZONTAL" ? pitch.last() : pitch.first()).toDouble(),
            fields["WIDTH"].value(0).toDouble()};
    if (!(l.pitch > 0 && l.width > 0 && std::isfinite(l.pitch) && std::isfinite(l.width)))
      throw Error("Invalid routing pitch/width on " + l.name);
    layers << l;
    t.routing.insert(l.name, l);
  }
  auto roles = p["layer_roles"];
  for (auto key : {"vertical", "horizontal", "io"})
    if (list(roles[key]).isEmpty())
      throw Error("Missing layer role " + QString(key));
  auto resolve = [&](QString role, QString fallback) -> Layer {
    for (auto n : list(roles[role.toStdString()]))
      for (auto l : layers)
        if (l.name == n)
          return l;
    for (auto l : layers)
      if (l.direction == fallback)
        return l;
    throw Error("Missing " + role + " routing layer");
  };
  t.vertical = resolve("vertical", "VERTICAL");
  t.horizontal = resolve("horizontal", "HORIZONTAL");
  t.io = resolve("io", "");
  t.power = t.horizontal;
  for (auto n : list(roles["power"])) {
    auto found = std::find_if(layers.begin(), layers.end(), [&](auto &l) { return l.name == n; });
    if (found != layers.end()) {
      t.power = *found;
      break;
    }
  }
  for (auto n : list(roles["obstruction"]))
    for (auto l : layers)
      if (l.name == n)
        t.obs << n;
  return t;
}
static Supplies supplies(const Options &o, double voltage) {
  if (!o.has("supply-map"))
    return {{{"VDD", "primary_power", voltage},
             {"VSS", "primary_ground", 0},
             {"VPP", "nwell", voltage},
             {"VBB", "pwell", 0}},
            {{{"*"}, "VDD", "VSS"}}};
  auto s = YAML::Load(readBytes(o.require("supply-map")).toStdString());
  Supplies result;
  QStringList names;
  for (auto it : s["supplies"]) {
    auto n = str(it.first);
    names << n;
    result.rails << Supply{n, str(it.second["type"]), it.second["voltage"].as<double>()};
  }
  for (auto r : s["pin_power"]) {
    for (auto k : {"power", "ground", "pwell", "nwell"})
      if ((r[k] || QString(k) == "power" || QString(k) == "ground") &&
          (!r[k] || !names.contains(str(r[k]))))
        throw Error("Undefined supply in " + QString(k));
    result.rules << Rule{list(r["pins"]), str(r["power"]), str(r["ground"])};
  }
  if (result.rules.isEmpty())
    throw Error("Supply map requires pin_power rules");
  return result;
}
static QString num(double x) { return QString::number(x, 'g', 12); }
static QString fixed(double x) { return QString::number(x, 'f', 4); }
static QString identifier(QString name, bool lef = false) {
  Re allowed(lef ? R"(^[A-Za-z_][A-Za-z0-9_.$]*(?:\[-?\d+\])?$)" : R"(^[A-Za-z_][A-Za-z0-9_$]*$)");
  return allowed.match(name).hasMatch() ? name : "\"" + name.replace('"', "\\\"") + "\"";
}
struct EdgePlan {
  double width = 0, height = 0, pitch = 0, length = 0, margin = 0;
  std::array<Layer, 4> layers;
  std::array<QList<Pin>, 4> pins;
};
static EdgePlan placeEdges(const Interface &design, const Technology &t, const Supplies &sup,
                           const Options &o) {
  const QString sides = "WSEN";
  EdgePlan plan;
  plan.layers.fill(t.io);
  for (const auto &spec : o.values.value("side-layer")) {
    auto pair = spec.split('=');
    int side = sides.indexOf(pair.value(0));
    if (pair.size() != 2 || pair[0].size() != 1 || side < 0 || !t.routing.contains(pair[1]))
      throw Error("Expected --side-layer W|S|E|N=ROUTING_LAYER");
    plan.layers[side] = t.routing.value(pair[1]);
  }
  double width = 0;
  for (const auto &layer : plan.layers) {
    width = std::max(width, layer.width);
    plan.pitch = std::max(plan.pitch, layer.pitch);
  }
  auto gridUp = [&](double x) { return std::ceil(x / t.grid - 1e-9) * t.grid; };
  plan.pitch = gridUp(std::max(plan.pitch, width + 2 * t.grid));
  if (o.has("pin-pitch")) {
    bool ok;
    plan.pitch = o.get("pin-pitch").toDouble(&ok);
    if (!ok || !std::isfinite(plan.pitch) || plan.pitch < width + 2 * t.grid - 1e-9 ||
        std::abs(gridUp(plan.pitch) - plan.pitch) > 1e-8)
      throw Error("Pin pitch must be on grid and leave space between pins");
  }
  plan.length = gridUp(std::max(2 * width, .12));
  plan.margin = gridUp(plan.length + width);
  if (o.has("outline")) {
    auto dims = o.get("outline").toLower().split('x');
    plan.width = dims.value(0).toDouble();
    plan.height = dims.value(1).toDouble();
    for (double x : {plan.width, plan.height})
      if (dims.size() != 2 || !std::isfinite(x) || x < 2 * plan.margin ||
          std::abs(gridUp(x) - x) > 1e-8)
        throw Error("Expected an on-grid --outline WIDTHxHEIGHT with room for edge pins");
  }
  QSet<QString> assigned;
  if (o.has("pin-order")) {
    auto lines = QString::fromUtf8(readBytes(o.get("pin-order"))).split('\n');
    int side = -1;
    bool busSort = false;
    QCollator sorter(QLocale(QLocale::English));
    sorter.setNumericMode(true);
    for (auto line : lines) {
      line = line.trimmed();
      if (line == "#BUS_SORT") {
        busSort = true;
        continue;
      }
      if (line.size() == 2 && line[0] == '#' && sides.contains(line[1])) {
        side = sides.indexOf(line[1]);
        continue;
      }
      line = line.section('#', 0, 0).trimmed();
      if (line.isEmpty())
        continue;
      Re pattern(Re::anchoredPattern(line));
      if (side < 0 || !pattern.isValid())
        throw Error("Invalid pin-order rule: " + line);
      QList<Pin> matches;
      for (const auto &p : design.pins)
        if (pattern.match(p.name).hasMatch()) {
          if (assigned.contains(p.name))
            throw Error("Multiple pin-order rules match " + p.name);
          matches << p;
          assigned.insert(p.name);
        }
      if (matches.isEmpty())
        throw Error("Pin-order rule matches no signal: " + line);
      if (busSort)
        std::sort(matches.begin(), matches.end(),
                  [&](const Pin &a, const Pin &b) { return sorter.compare(a.name, b.name) < 0; });
      plan.pins[side].append(matches);
    }
  }
  auto extent = [&](int side) { return side % 2 == 0 ? plan.height : plan.width; };
  for (const auto &p : design.pins)
    if (!assigned.contains(p.name)) {
      int best = 0;
      for (int j = 1; j < 4; ++j) {
        double cap = extent(j) > 0 ? extent(j) - 2 * plan.margin + plan.pitch : 1;
        double bestCap = extent(best) > 0 ? extent(best) - 2 * plan.margin + plan.pitch : 1;
        if ((plan.pins[j].size() + 1) / cap < (plan.pins[best].size() + 1) / bestCap)
          best = j;
      }
      plan.pins[best] << p;
    }
  auto required = [&](int i) {
    return gridUp(2 * plan.margin + std::max(0, plan.pins[i].size() - 1) * plan.pitch);
  };
  if (!o.has("outline")) {
    plan.width =
        std::max({required(1), required(3), gridUp(2 * plan.margin + t.power.width + t.grid)});
    plan.height = std::max({required(0), required(2),
                            gridUp(2 * plan.margin + sup.rails.size() * (t.power.width + t.grid))});
  }
  for (int side = 0; side < 4; ++side)
    if (required(side) > extent(side) + 1e-8)
      throw Error("Pin pitch and pin count exceed the " + QString(sides[side]) + " edge");
  return plan;
}
static QString lefText(const Interface &design, const Technology &t, const Supplies &s,
                       const Options &o) {
  auto snap = [&](double v) {
    return std::nearbyint(std::nearbyint(v / t.grid) * t.grid * 10000) / 10000;
  };
  double w = snap(std::max({t.vertical.width, t.horizontal.width, t.io.width, .018}));
  double pitch =
      snap(std::max(2 * w, 4 * std::max({t.vertical.pitch, t.horizontal.pitch, t.io.pitch})));
  if (pitch <= 0)
    throw Error("Routing pitch is below manufacturing grid");
  if (w <= 0)
    throw Error("Pin width is below manufacturing grid");
  double len = snap(std::max(.12, pitch * 2)), step = snap(len + w), margin = snap(4 * pitch);
  double size =
      std::min(90., snap(std::max(20., 2 * margin + std::ceil(design.pins.size() / 4.) * pitch)));
  QVector<int> rings;
  // Each inset ring needs its own corner clearance from the two perpendicular sides.
  std::optional<EdgePlan> edges;
  if (o.has("outline") || o.has("pin-order") || o.has("side-layer") || o.has("pin-pitch"))
    edges = placeEdges(design, t, s, o);
  while (!edges) {
    rings.clear();
    int capacity = 0;
    for (int lane = 0; capacity < design.pins.size(); ++lane) {
      double inset = lane * step;
      if (inset + margin + w / 2 >= size / 2)
        break;
      int slots = int(std::floor((size - 2 * (inset + margin)) / pitch)) + 1;
      rings << slots;
      capacity += 4 * slots;
    }
    if (capacity >= design.pins.size() && margin + rings.size() * step < size / 2)
      break;
    double next = snap(size + 10);
    if (next <= size)
      throw Error("Grid too coarse for pin placement");
    size = next;
  }
  QString text;
  bool separateRails = t.io.name == t.power.name || size / (s.rails.size() + 1) <= len + t.grid;
  double height = separateRails ? snap(size + s.rails.size() * step + w) : size;
  QTextStream out(&text);
  if (edges) {
    size = edges->width;
    height = edges->height;
  }
  auto macro = identifier(design.module, true);
  out << "VERSION 5.8 ;\nBUSBITCHARS \"[]\" ;\nDIVIDERCHAR \"/\" ;\nMACRO " << macro
      << "\n  CLASS BLOCK ;\n  ORIGIN 0 0 ;\n  FOREIGN " << macro << " 0 0 ;\n  SIZE "
      << fixed(size) << " BY " << fixed(height) << " ;\n  SYMMETRY X Y ;\n";
  auto emitPin = [&](QString n, QString dir, QString layer, QString use, double x1, double y1,
                     double x2, double y2) {
    n = identifier(n, true);
    out << "  PIN " << n << "\n    DIRECTION " << dir.toUpper() << " ;\n    USE " << use << " ;\n";
    if (use == "SIGNAL")
      out << (dir == "input" ? "    ANTENNAGATEAREA" : "    ANTENNADIFFAREA") << " 0.001 ;\n";
    out << "    PORT\n       LAYER " << layer << " ;\n          RECT " << fixed(x1) << " "
        << fixed(y1) << " " << fixed(x2) << " " << fixed(y2) << " ;\n   END\n  END " << n << "\n";
  };
  if (edges)
    for (int side = 0; side < 4; ++side) {
      bool verticalEdge = side % 2 == 0;
      double extent = verticalEdge ? height : size;
      const auto &pins = edges->pins[side];
      auto layer = edges->layers[side];
      double start = (extent - (pins.size() - 1) * edges->pitch) / 2;
      for (int j = 0; j < pins.size(); ++j) {
        double center = start + j * edges->pitch;
        double a = snap(center - layer.width / 2), b = snap(center + layer.width / 2);
        double end = verticalEdge ? size : height;
        double lo = side < 2 ? 0 : snap(end - edges->length), hi = side < 2 ? edges->length : end;
        emitPin(pins[j].name, pins[j].direction, layer.name, "SIGNAL", verticalEdge ? lo : a,
                verticalEdge ? a : lo, verticalEdge ? hi : b, verticalEdge ? b : hi);
      }
    }
  int i = 0;
  for (int lane = 0; lane < rings.size(); ++lane) {
    int slotsPerSide = rings[lane];
    for (int slot = 0; slot < 4 * slotsPerSide && i < design.pins.size(); ++slot, ++i) {
      int side = slot / slotsPerSide;
      double pos = snap(lane * step + margin + (slot % slotsPerSide) * pitch),
             a = snap(pos - w / 2), b = snap(pos + w / 2),
             edge = snap(side < 2 ? lane * step : size - lane * step);
      double lo = side < 2 ? edge : snap(edge - len), hi = side < 2 ? snap(edge + len) : edge;
      bool h = side % 2 == 0;
      auto pin = design.pins[i];
      emitPin(pin.name, pin.direction, t.io.name, "SIGNAL", h ? lo : a, h ? a : lo, h ? hi : b,
              h ? b : hi);
    }
  }
  for (int i = 0; i < s.rails.size(); i++) {
    auto rail = s.rails[i];
    double y =
        separateRails ? snap(size + w + i * step) : snap(size * (i + 1) / (s.rails.size() + 1));
    double railX = 0, railEnd = size, railWidth = len;
    if (edges) {
      railX = edges->margin;
      railEnd = size - railX;
      railWidth = std::max(t.grid, snap(t.power.width));
      if (railEnd <= railX || height - 2 * railX < s.rails.size() * (railWidth + t.grid))
        throw Error("Outline has insufficient space for supply pins");
      y = snap(railX + i * (height - 2 * railX) / s.rails.size());
    }
    emitPin(rail.name, "inout", t.power.name,
            (rail.type == "primary_ground" || rail.type == "pwell") ? "GROUND" : "POWER", railX, y,
            railEnd, snap(y + railWidth));
  }
  if (!t.obs.isEmpty()) {
    out << "  OBS\n";
    for (auto l : t.obs)
      out << "    LAYER " << l << " ;\n      RECT 0.0000 0.0000 " << fixed(size) << " "
          << fixed(height) << " ;\n";
    out << "  END\n";
  }
  out << "END " << macro << "\nEND LIBRARY\n";
  return text;
}
// A group scan stops at its closing brace. A document scan checks through EOF.
static int scanBraces(const QString &text, std::optional<int> groupStart = std::nullopt) {
  bool quoted = false, escaped = false, comment = false;
  int depth = 0, begin = groupStart ? text.indexOf('{', *groupStart) : 0;
  for (int i = begin; i >= 0 && i < text.size(); i++) {
    auto c = text[i];
    if (comment) {
      if (text.midRef(i, 2) == "*/") {
        comment = false;
        i++;
      }
      continue;
    }
    if (quoted) {
      if (escaped)
        escaped = false;
      else if (c == '\\')
        escaped = true;
      else if (c == '"')
        quoted = false;
      continue;
    }
    if (text.midRef(i, 2) == "//") {
      const int newline = text.indexOf('\n', i + 2);
      i = newline < 0 ? text.size() : newline;
      continue;
    }
    if (text.midRef(i, 2) == "/*") {
      comment = true;
      i++;
      continue;
    }
    if (c == '"') {
      quoted = true;
      continue;
    }
    if (c == '{')
      depth++;
    if (c == '}') {
      if (--depth < 0)
        throw Error("Unexpected closing brace in Liberty");
      if (groupStart && depth == 0)
        return i + 1;
    }
  }
  if (!groupStart && !quoted && !comment && depth == 0)
    return text.size();
  throw Error("Unbalanced Liberty group, string or comment");
}
static QString group(QString text, QString type, QString name) {
  Re re("^[ \\t]*" + type + "\\s*\\(\\s*\"?" + Re::escape(name) + "\"?\\s*\\)\\s*\\{",
        Re::MultilineOption);
  auto m = re.match(text);
  if (!m.hasMatch())
    throw Error("Missing Liberty " + type + " " + name);
  return text.mid(m.capturedStart(), scanBraces(text, m.capturedStart()) - m.capturedStart());
}
static QString filtered(QString text, bool timing) {
  QStringList lines = text.split('\n'), out;
  for (int i = 0; i < lines.size(); ++i) {
    QString l = lines[i].trimmed();
    auto k = l.section(Re("[ (:]"), 0, 0);
    bool skip =
        timing
            ? (l.contains('{') && !QStringList{"timing", "cell_rise", "cell_fall",
                                               "rise_transition", "fall_transition"}
                                       .contains(k))
            : (k == "output_current_template" || k == "normalized_driver_waveform" ||
               Re(R"((?:lu_table_template|power_lut_template)\s*\(\s*(ccsn_|receiver_cap_power_template|waveform_template_name))")
                   .match(l)
                   .hasMatch());
    if (!timing &&
        Re(R"(^(voltage_map\s*\(|default_(?:inout_|input_|output_)?pin_cap\s*:|receiver_capacitance_|define\s*\(\s*(?:load_cap_|char_when\s*,\s*receiver_capacitance|is_propagating\s*,\s*receiver_capacitance)))")
            .match(l)
            .hasMatch())
      continue;
    if (timing &&
        Re("^(output_current_|receiver_capacitance|ocv_|ccs|propagating_ccb)").match(l).hasMatch())
      skip = true;
    if (skip) {
      if (l.contains('{')) {
        QString rest = lines.mid(i).join('\n');
        i += rest.left(scanBraces(rest, 0)).count('\n');
      }
      continue;
    }
    out << lines[i];
  }
  return out.join('\n');
}
static QString libertyText(const Interface &design, const Technology &t, const Supplies &s,
                           const Options &o) {
  QString maps;
  for (auto r : s.rails)
    maps += " voltage_map (" + r.name + ", " + num(r.voltage) + ");\n";
  QString header, arc;
  bool donor = o.has("ref-lib");
  if (donor) {
    auto ref = QString::fromUtf8(readBytes(o.get("ref-lib")));
    auto first = Re(R"(^[ \t]*cell\s*\()", Re::MultilineOption).match(ref);
    if (!first.hasMatch())
      throw Error("No reference Liberty cells");
    header = filtered(ref.left(first.capturedStart()).trimmed(), false);
    header.replace(Re(R"(library\s*\([^)]*\))"),
                   "library (" + identifier(design.module + "_nldm") + ")");
    header.replace(Re("\\bCCS\\b"), "NLDM");
    header += "\n" + maps;
    arc = filtered(group(group(group(ref, "cell", o.get("donor-cell", "BUF_X1")), "pin",
                               o.get("donor-output-pin", "Z")),
                         "timing", ""),
                   true);
    Re related(R"(related_pin\s*:\s*[^;]+;)");
    if (!arc.contains(related))
      arc.insert(arc.indexOf('{') + 1, "\n        related_pin : \"@PINS@\";");
    else
      arc.replace(related, "related_pin : \"@PINS@\";");
  } else {
    header = QString::fromUtf8(readBytes(":/synthetic.lib.in"));
    header.replace("@LIBRARY@", identifier(design.module + "_nldm"))
        .replace("@VOLTAGE@", num(t.voltage))
        .replace("@VOLTAGE_MAPS@\n", maps);
    arc = "timing () {\n  related_pin : \"@PINS@\";\n  timing_sense : \"non_unate\";\n";
    for (QString name : {"cell_rise", "cell_fall", "rise_transition", "fall_transition"})
      arc += "  " + name +
             " (ghostcell_delay_template) {\n    index_1 (\"0.010, 0.300\");\n    index_2 "
             "(\"0.001, 0.100\");\n    values (\"0.001, 0.001\", \"0.001, 0.001\");\n  }\n";
    arc += "}";
  }
  QString text;
  QTextStream out(&text);
  out << header << "  cell (" << identifier(design.module) << ") {\n    area : 1;\n";
  if (!donor)
    out << "    cell_leakage_power : 0;\n";
  for (auto r : s.rails) {
    out << "    pg_pin (" << identifier(r.name) << ") {\n     voltage_name : " << r.name
        << ";\n     pg_type : " << r.type << ";\n";
    if (r.type == "pwell" || r.type == "nwell")
      out << "     physical_connection : device_layer;\n";
    out << "    }\n";
  }
  QStringList inputs;
  int index = 0;
  for (auto pin : design.pins) {
    if (pin.direction != "output")
      inputs << pin.name;
  }
  bool ok;
  int cap = o.get("max-related-pins-per-output", "4").toInt(&ok);
  if (!ok || cap < 0)
    throw Error("Invalid related-pin count");
  int count = cap ? std::min(cap, inputs.size()) : inputs.size();
  for (auto pin : design.pins) {
    const Rule *rule = nullptr;
    for (const auto &r : s.rules) {
      for (auto pat : r.patterns)
        if (fnmatch(pat.toUtf8(), pin.name.toUtf8(), 0) == 0 ||
            fnmatch(pat.toUtf8(), pin.parent.toUtf8(), 0) == 0) {
          rule = &r;
          break;
        }
      if (rule)
        break;
    }
    if (!rule)
      throw Error("No power rule for " + pin.name);
    out << "    pin (" << identifier(pin.name) << ") {\n      direction : \"" << pin.direction
        << "\";\n      related_power_pin : \"" << rule->power
        << "\";\n      related_ground_pin : \"" << rule->ground << "\";\n";
    if (pin.direction == "output" && count) {
      QStringList related;
      for (int j = 0; j < count; j++)
        related << inputs[(qint64(index) * count + j) % inputs.size()];
      index++;
      auto block = arc;
      block.replace("@PINS@", related.join(' '));
      for (auto line : block.split('\n'))
        out << "      " << line << "\n";
    }
    out << "    }\n";
  }
  out << "  }\n}\n";
  return text;
}
QByteArray gzipBytes(const QByteArray &data) {
  z_stream z{};
  if (deflateInit2(&z, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 31, 8, Z_DEFAULT_STRATEGY) != Z_OK)
    throw Error("Cannot initialize gzip");
  QByteArray compressed(deflateBound(&z, data.size()), Qt::Uninitialized);
  z.next_in = (Bytef *)data.constData();
  z.avail_in = data.size();
  z.next_out = (Bytef *)compressed.data();
  z.avail_out = compressed.size();
  int code = deflate(&z, Z_FINISH);
  compressed.resize(z.total_out);
  deflateEnd(&z);
  if (code != Z_STREAM_END)
    throw Error("Cannot compress output");
  return compressed;
}
static void checkPinGeometry(const Object &pins, const Array &size, bool strictBounds,
                             QStringList &warnings) {
  struct Shape {
    QString pin;
    QRectF bounds;
    QPainterPath path;
  };
  QMap<QString, QVector<Shape>> layers;
  double width = size.at(0).toString().toDouble(), height = size.at(1).toString().toDouble();
  if (!(width > 0 && height > 0))
    throw Error("Invalid LEF macro size");
  QSet<QString> protruding;
  for (auto it = pins.begin(); it != pins.end(); ++it) {
    auto shapes = it.value().toObject()["geometry"].toArray();
    if (shapes.isEmpty())
      throw Error("No conductive geometry on pin " + it.key());
    for (auto item : shapes) {
      auto g = item.toObject();
      auto r = g["rect"].toArray();
      QPointF lo(r.at(0).toString().toDouble(), r.at(1).toString().toDouble());
      QPointF hi(r.at(2).toString().toDouble(), r.at(3).toString().toDouble());
      Shape shape{it.key(), QRectF(lo, hi), {}};
      auto layer = g["layer"].toString();
      if (layer.isEmpty() || shape.bounds.isEmpty())
        throw Error("Invalid conductive geometry on pin " + it.key());
      if (lo.x() < 0 || lo.y() < 0 || hi.x() > width || hi.y() > height) {
        if (strictBounds)
          throw Error("Out-of-bounds pin " + it.key());
        protruding.insert(it.key());
      }
      if (g.contains("polygon")) {
        QPolygonF polygon;
        for (auto v : g["polygon"].toArray()) {
          auto point = v.toArray();
          polygon << QPointF(point.at(0).toString().toDouble(), point.at(1).toString().toDouble());
        }
        shape.path.addPolygon(polygon);
        shape.path.closeSubpath();
      } else
        shape.path.addRect(shape.bounds);
      layers[layer].append(shape);
    }
  }
  if (!protruding.isEmpty())
    warnings << QString("%1 pin(s) extend beyond the placement outline").arg(protruding.size());
  for (auto &shapes : layers) {
    std::sort(shapes.begin(), shapes.end(),
              [](const Shape &a, const Shape &b) { return a.bounds.left() < b.bounds.left(); });
    for (int i = 0; i < shapes.size(); ++i) {
      const auto &a = shapes[i];
      for (int j = i + 1; j < shapes.size() && shapes[j].bounds.left() < a.bounds.right(); ++j) {
        const auto &b = shapes[j];
        if (a.pin != b.pin && a.bounds.intersects(b.bounds) &&
            !a.path.intersected(b.path).isEmpty())
          throw Error("Overlapping pin geometry: " + a.pin + " and " + b.pin);
      }
    }
  }
}
static QString validate(const Interface &d, const Technology &t, const Options &o, QString lef,
                        QString lib, QSet<QString> claimed, bool generated) {
  QStringList warnings;
  QStringList expected, pgLef, pgLib;
  for (auto pin : d.pins)
    expected << pin.name;
  QMap<QString, QString> supplyTypes;
  for (const auto &rail : supplies(o, t.voltage).rails)
    supplyTypes.insert(rail.name, rail.type);
  if (!lef.isEmpty()) {
    auto macros = parseLef(QString::fromUtf8(readBytes(lef)));
    auto m = macros[d.module].toObject();
    if (m.isEmpty() || m["size"].toArray().size() != 2)
      throw Error("Missing LEF macro or SIZE: " + d.module);
    auto pins = m["pins"].toObject();
    QStringList obsLayers;
    for (auto item : m["obstructions"].toArray())
      obsLayers << item.toObject()["layer"].toString();
    obsLayers.removeDuplicates();
    if (obsLayers.isEmpty())
      warnings << "No LEF obstruction layers";
    for (auto layer : obsLayers)
      if (generated ? !t.obs.contains(layer) : !t.knownLayers.contains(layer))
        warnings << "Unexpected obstruction layer " + layer;
    checkPinGeometry(pins, m["size"].toArray(), generated || o.has("strict-bounds"), warnings);
    for (auto n : pins.keys()) {
      QString use = pins[n].toObject()["use"].toString();
      if (use == "POWER" || use == "GROUND")
        pgLef << n;
      else if (!expected.contains(n))
        throw Error("Extra signal pin " + n);
    }
    QStringList ioLayers{t.io.name};
    for (const auto &mapping : o.values.value("side-layer"))
      ioLayers << mapping.section('=', 1);
    for (auto pin : d.pins) {
      if (pgLef.contains(pin.name)) {
        claimed.insert(pin.name);
        expected.removeAll(pin.name);
        continue;
      }
      auto p = pins[pin.name].toObject();
      if (p["direction"].toString().section(' ', 0, 0).toLower() != pin.direction ||
          (p["use"] != "SIGNAL" && (generated || (p["use"] != "CLOCK" && p["use"] != "ANALOG"))))
        throw Error("Missing or mismatched LEF pin " + pin.name);
      for (auto item : p["geometry"].toArray()) {
        auto g = item.toObject();
        auto layer = g["layer"].toString();
        if (generated ? !ioLayers.contains(layer) : !t.knownLayers.contains(layer))
          warnings << "Unexpected layer on " + pin.name;
      }
    }
    for (const auto &n : claimed)
      if (!pgLef.contains(n))
        throw Error("Missing LEF supply " + n);
    if (o.has("with-klayout"))
      checkLayout(lef, o.get("tech-lef"), pins.keys());
  }
  // Alias only rails evidenced by the physical view; never rewrite signal names.
  if (o.has("supply-alias")) {
    if (lef.isEmpty() || lib.isEmpty())
      throw Error("--supply-alias requires both --lef and --lib");
    QMap<QString, QString> aliases;
    for (const auto &mapping : o.values.value("supply-alias")) {
      auto names = mapping.split('=');
      if (names.size() != 2 || !pgLef.contains(names[0]) || names[1].isEmpty() ||
          aliases.contains(names[0]))
        throw Error("Expected --supply-alias EXISTING_LEF_RAIL=LIB_RAIL");
      aliases[names[0]] = names[1];
    }
    QSet<QString> mapped;
    for (auto &n : pgLef) {
      auto target = aliases.value(n, n);
      if (mapped.contains(target))
        throw Error("Overlapping supply aliases for " + target);
      mapped.insert(target);
      n = target;
    }
    QSet<QString> libClaims;
    for (const auto &n : claimed)
      libClaims.insert(aliases.value(n, n));
    claimed = libClaims;
  }
  if (!lib.isEmpty()) {
    auto text = QString::fromUtf8(readBytes(lib));
    scanBraces(text);
    auto iface = libertyInterface(text, d.module);
    if (iface.voltage.isEmpty())
      warnings << "Liberty nominal voltage missing";
    else if (std::abs(iface.voltage.toDouble() - t.voltage) > 1e-6)
      throw Error("Liberty nominal voltage mismatch");
    pgLib = iface.supplies.keys();
    for (auto i = iface.supplies.begin(); i != iface.supplies.end(); ++i) {
      if (supplyTypes.contains(i.key()) && supplyTypes[i.key()] != i.value())
        throw Error("Mismatched Liberty pg_type on " + i.key());
      for (const auto &pin : d.pins)
        if (pin.name == i.key() && expected.contains(pin.name) && pin.direction != "inout")
          throw Error("RTL signal declared as a Liberty supply: " + pin.name);
      expected.removeAll(i.key());
    }
    for (const auto &n : iface.pins.keys()) {
      if (pgLef.contains(n) || claimed.contains(n) ||
          (!expected.contains(n) && supplyTypes.contains(n))) {
        iface.pins.remove(n);
        pgLib << n;
      }
    }
    for (const auto &pin : d.pins)
      if (expected.contains(pin.name) && iface.pins.value(pin.name) != pin.direction)
        throw Error("Missing or mismatched Liberty pin " + pin.name);
    expected.sort();
    if (iface.pins.keys() != expected) {
      auto extra = iface.pins.keys();
      for (const auto &n : expected)
        extra.removeAll(n);
      throw Error("Liberty signal interface differs from RTL; extra pins: " + extra.join(", "));
    }
    for (const auto &n : claimed)
      if (!pgLib.contains(n))
        throw Error("Missing Liberty supply " + n);
    if (o.has("with-yosys")) {
      QTemporaryDir tmp;
      auto p = tmp.filePath("check.lib"), result = tmp.filePath("ports.json");
      writeBytes(p, text.toUtf8());
      runTool("yosys", {"-p", "read_liberty -lib \"" + p + "\"; write_json \"" + result + "\""});
      auto modules = QJsonDocument::fromJson(readBytes(result)).object()["modules"].toObject();
      if (!modules.contains(d.module))
        throw Error("Yosys did not import cell " + d.module);
      auto ports = modules[d.module].toObject()["ports"].toObject();
      QMap<QString, QString> actual;
      for (auto i = ports.begin(); i != ports.end(); ++i) {
        if (pgLib.contains(i.key()))
          continue;
        auto port = i.value().toObject();
        int width = port["bits"].toArray().size(), offset = port["offset"].toInt();
        for (int bit = 0; bit < width; ++bit) {
          QString name = i.key();
          if (width != 1 || !iface.pins.contains(name))
            name += "[" + QString::number(offset + bit) + "]";
          actual[name] = port["direction"].toString();
        }
      }
      if (actual != iface.pins)
        throw Error("Yosys signal interface differs from RTL");
    }
  }
  if (!lib.isEmpty() && !lef.isEmpty()) {
    pgLef.sort();
    pgLib.sort();
    if (pgLef != pgLib)
      throw Error("LEF and Liberty power pins differ");
  }
  return warnings.isEmpty() ? "validate: OK (no issues found)\n"
                            : "validate: [warning] " + warnings.join("\n") + "\n";
}
Result generate(const QString &kind, const Options &o) {
  o.require("rtl");
  auto d = elaborate(o.values.value("rtl"), o.get("module"));
  auto t = technology(o);
  QString lef = o.get("lef"), lib = o.get("lib");
  auto s = supplies(o, t.voltage);
  QSet<QString> claimed;
  auto requested = o.values.value("rtl-supply");
  for (const auto &rail : s.rails) {
    for (int i = d.pins.size() - 1; i >= 0; --i) {
      const auto &pin = d.pins[i];
      if (rail.name == pin.name && pin.name == pin.parent &&
          (pin.direction == "inout" || requested.contains(pin.name))) {
        claimed.insert(pin.name);
        d.pins.removeAt(i);
      }
    }
  }
  for (const auto &n : requested)
    if (!claimed.contains(n))
      throw Error("--rtl-supply requires a scalar RTL port and a rail named " + n);
  if (kind == "validate") {
    if (lef.isEmpty() && lib.isEmpty())
      throw Error("Provide --lef or --lib");
    return {validate(d, t, o, lef, lib, claimed, false)};
  }
  if (QFileInfo(d.module).fileName() != d.module)
    throw Error("Module name cannot be used as a filename");
  QDir dir(o.get("out-dir", "out"));
  auto base = dir.absoluteFilePath(d.module);
  QTemporaryDir stage;
  if (!stage.isValid())
    throw Error("Cannot stage generation outputs");
  QMap<QString, QString> files;
  for (const auto &pin : d.pins)
    for (const auto &rail : s.rails)
      if (rail.name == pin.name)
        throw Error("Signal and supply share pin name " + pin.name);
  QStringList rtlNames;
  for (const auto &file : o.values.value("rtl"))
    rtlNames << QFileInfo(file).fileName();
  QStringList meta{"Generated by ghostcell",
                   "Generated at UTC: " + now(),
                   "Module: " + d.module,
                   "PDK: " + t.name,
                   "RTL: " + rtlNames.join(", "),
                   "Tech LEF: " + QFileInfo(o.get("tech-lef")).fileName(),
                   "Supply map: " + (o.has("supply-map") ? QFileInfo(o.get("supply-map")).fileName()
                                                         : QString("built-in default"))};
  QStringList rails;
  for (auto rail : s.rails)
    rails << rail.name + "=" + num(rail.voltage) + "V/" + rail.type;
  int in = 0, out = 0;
  for (auto pin : d.pins) {
    if (pin.direction != "output")
      in++;
    if (pin.direction != "input")
      out++;
  }
  meta << "Script: ghostcell"
       << QString("Ports %1, bit pins: %2, inputs: %3, outputs: %4")
              .arg(d.ports)
              .arg(d.pins.size())
              .arg(in)
              .arg(out)
       << "Max related pins per output: " + o.get("max-related-pins-per-output", "4")
       << "Supplies: " + rails.join(", ");
  if (kind != "lef") {
    lib = stage.filePath(d.module + ".lib.gz");
    writeBytes(
        lib,
        gzipBytes(("/*\n * " + meta.join("\n * ") + "\n */\n" + libertyText(d, t, s, o)).toUtf8()));
    files[base + ".lib.gz"] = lib;
  }
  if (kind != "lib") {
    lef = stage.filePath(d.module + ".lef");
    writeBytes(lef, ("# " + meta.join("\n# ") + "\n" + lefText(d, t, s, o)).toUtf8());
    files[base + ".lef"] = lef;
  }
  QString output = "module=" + d.module + " pdk=" + t.name + "\nports=" + QString::number(d.ports) +
                   " bit_pins=" + QString::number(d.pins.size()) +
                   " inputs=" + QString::number(in) + " outputs=" + QString::number(out) + "\n";
  if (!lib.isEmpty())
    output += "lib=" + base + ".lib.gz\n";
  if (!lef.isEmpty())
    output += "lef=" + base + ".lef\n";
  if (!o.has("no-validate"))
    output += validate(d, t, o, lef, lib, claimed, true);
  publishFiles(files, {}, o.get("project"), "gen-" + kind);
  return {output, lef.isEmpty() ? QString() : base + ".lef"};
}
} // namespace gc
