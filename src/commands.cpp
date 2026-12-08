#include "engine.h"
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QSaveFile>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#include <zlib.h>

static void loadResources() { Q_INIT_RESOURCE(resources); }
namespace gc {
QString absolute(QString path) { return QDir::cleanPath(QFileInfo(path).absoluteFilePath()); }
QString now() { return QDateTime::currentDateTimeUtc().toString(Qt::ISODate); }
QString json(Object o) {
  return QString::fromUtf8(QJsonDocument(o).toJson(QJsonDocument::Compact)) + "\n";
}
QString digest(const QByteArray &b) {
  return QCryptographicHash::hash(b, QCryptographicHash::Sha256).toHex();
}
QString fileDigest(QString path) {
  QFile file(path);
  QCryptographicHash hash(QCryptographicHash::Sha256);
  if (!file.open(QIODevice::ReadOnly) || !hash.addData(&file))
    throw Error("Cannot hash " + path);
  return hash.result().toHex();
}
QByteArray readBytes(QString path) {
  QFile file(path);
  if (!file.open(QIODevice::ReadOnly))
    throw Error(path + ": " + file.errorString());
  if (file.peek(2) != QByteArray::fromHex("1f8b"))
    return file.readAll();
  file.close();
  gzFile stream = gzopen(QFile::encodeName(path), "rb");
  if (!stream)
    throw Error("Cannot open " + path);
  QByteArray result;
  char buf[65536];
  int n;
  while ((n = gzread(stream, buf, sizeof buf)) > 0)
    result.append(buf, n);
  int closed = gzclose(stream);
  if (n < 0 || closed != Z_OK)
    throw Error("Invalid compressed file " + path);
  return result;
}
void writeBytes(QString path, const QByteArray &bytes) {
  QDir().mkpath(QFileInfo(path).absolutePath());
  QSaveFile out(path);
  if (!out.open(QIODevice::WriteOnly) || out.write(bytes) != bytes.size() || !out.commit())
    throw Error(path + ": " + out.errorString());
}
QString Options::require(QString key) const {
  if (get(key).isEmpty())
    throw Error("Missing --" + key);
  return get(key);
}
QString klayoutTool() {
  QString exe = QStandardPaths::findExecutable("strm2txt");
  if (exe.isEmpty())
    exe =
        QStandardPaths::findExecutable("strm2txt", {"/usr/lib/klayout", "/usr/local/lib/klayout"});
  return exe;
}
QString runTool(QString program, QStringList args) {
  if (program.isEmpty())
    throw Error("Required tool is missing");
  QProcess p;
  if (QFileInfo(program).fileName() == "strm2txt") {
    auto env = QProcessEnvironment::systemEnvironment();
    env.insert("LD_LIBRARY_PATH",
               QFileInfo(program).absolutePath() + ":" + env.value("LD_LIBRARY_PATH"));
    p.setProcessEnvironment(env);
  }
  p.start(program, args);
  if (!p.waitForStarted())
    throw Error(program + ": " + p.errorString());
  if (!p.waitForFinished(120000)) {
    p.kill();
    p.waitForFinished();
    throw Error(program + " timed out");
  }
  QString output =
      QString::fromUtf8(p.readAllStandardOutput()) + QString::fromUtf8(p.readAllStandardError());
  if (p.exitStatus() != QProcess::NormalExit || p.exitCode())
    throw Error(program + ": " + output.right(3000));
  return output;
}
void checkLayout(QString file, QString tech, QStringList expectedPins) {
  QTemporaryDir dir;
  if (!dir.isValid())
    throw Error("Cannot create validation directory");
  auto input = dir.filePath("input.lef");
  writeBytes(input, readBytes(file));
  QStringList args;
  if (!tech.isEmpty()) {
    auto p = dir.filePath("tech.lef");
    writeBytes(p, readBytes(tech));
    args << "--lefdef-lefs" << p;
  }
  auto output = dir.filePath("check.txt");
  try {
    runTool(klayoutTool(), args << input << output);
  } catch (const Error &e) {
    throw Error("KLayout rejected LEF: " + QString::fromUtf8(e.what()));
  }
  if (!expectedPins.isEmpty()) {
    QStringList actual;
    int cells = 0;
    QRegularExpression label(R"(\{([^{}]*)\}$)");
    for (auto line : QString::fromUtf8(readBytes(output)).split('\n')) {
      if (line.startsWith("begin_cell "))
        cells++;
      if (line.startsWith("text "))
        actual << label.match(line).captured(1);
    }
    actual.removeDuplicates();
    actual.sort();
    expectedPins.sort();
    if (cells != 1 || actual != expectedPins)
      throw Error("KLayout cell or pin interface differs from the LEF abstract");
  }
}
class Lock {
  int fd;

public:
  explicit Lock(QString path, bool directory = false) {
    fd = ::open(QFile::encodeName(path), directory ? O_DIRECTORY | O_RDONLY : O_CREAT | O_RDWR,
                0600);
    if (fd < 0)
      throw Error("Cannot open lock " + path);
    if (flock(fd, LOCK_EX)) {
      close(fd);
      throw Error("Cannot lock " + path);
    }
  }
  void sync() {
    if (::fsync(fd))
      throw Error("Cannot sync directory");
  }
  ~Lock() { close(fd); }
};
Object readDocument(QString path, Object *parsed) {
  QFile raw(path);
  if (!raw.open(QIODevice::ReadOnly))
    throw Error(raw.errorString());
  auto bytes = raw.readAll();
  if (bytes.startsWith(QByteArray::fromHex("1f8b")))
    throw Error("Open a plain LEF for editing; compressed LEFs can be compared directly");
  auto macros = parseLef(QString::fromUtf8(bytes), parsed && bytes.size() <= largeLefBytes);
  if (parsed)
    *parsed = macros;
  if (macros.isEmpty())
    throw Error("No MACRO in " + path);
  return {{"schema", "ghostcell-lef-document-v1"},
          {"path", absolute(path)},
          {"sha256", digest(bytes)},
          {"content", QString::fromUtf8(bytes)},
          {"macros", Array::fromStringList(macros.keys())}};
}
Object saveDocument(QString path, QByteArray bytes, QString expected, bool create,
                    QString project) {
  if (!create && !QRegularExpression("^[0-9a-f]{64}$").match(expected).hasMatch())
    throw Error("Expected a SHA-256 hash");
  if (path.endsWith(".gz", Qt::CaseInsensitive))
    throw Error("Save the editable LEF with a .lef extension");
  QFileInfo info(path);
  if (info.isSymLink())
    path = info.symLinkTarget();
  QTemporaryDir tmp;
  if (!tmp.isValid())
    throw Error("Cannot stage LEF");
  auto staged = tmp.filePath("input.lef");
  writeBytes(staged, bytes);
  checkLayout(staged, {});
  if (parseLef(QString::fromUtf8(bytes)).isEmpty())
    throw Error("No MACRO block");
  publishFiles({{absolute(path), staged}}, {}, project, "lef-write", expected, create);
  return {{"schema", "ghostcell-lef-write-result-v1"},
          {"path", absolute(path)},
          {"sha256", digest(bytes)},
          {"bytes", bytes.size()}};
}
static Object objectFile(QString path) {
  QJsonParseError e;
  auto d = QJsonDocument::fromJson(readBytes(path), &e);
  if (!d.isObject())
    throw Error(path + ": invalid JSON " + e.errorString());
  return d.object();
}
static QString displayPath(QString root, QString path) {
  auto rel = QDir(root).relativeFilePath(absolute(path));
  return rel.startsWith("../") ? absolute(path) : rel;
}
static Object artifact(QString p) {
  bool exists = QFileInfo(p).isFile();
  return {{"exists", exists}, {"sha256", exists ? QJsonValue(fileDigest(p)) : QJsonValue()}};
}
static Object manifest(QString root) {
  auto m = objectFile(root + "/.ghostcell/project.json");
  if (m["schema"] != "ghostcell-project-v1" || !m["tracked_files"].isArray())
    throw Error("Invalid project manifest");
  return m;
}
static Object state(QString root) {
  auto f = root + "/.ghostcell/state.json";
  if (!QFileInfo::exists(f))
    return {{"schema", "ghostcell-project-state-v1"}, {"revision", 0}, {"artifacts", Object{}}};
  return objectFile(f);
}
static void record(QString root, QString op, QStringList paths) {
  if (root.isEmpty())
    return;
  manifest(root);
  Lock lock(root + "/.ghostcell/state.lock");
  auto s = state(root);
  auto files = s["artifacts"].toObject();
  for (auto p : paths)
    files[displayPath(root, p)] = artifact(p);
  s["artifacts"] = files;
  s["revision"] = s["revision"].toInt() + 1;
  s["last_operation"] = op;
  s["updated_at"] = now();
  writeBytes(root + "/.ghostcell/state.json", json(s).toUtf8());
}
// All destinations in a batch share one directory. Serialize publishers, prepare every
// replacement before renaming, and keep hard links for rollback through project recording.
void publishFiles(const QMap<QString, QString> &staged, QStringList remove, QString project,
                  QString operation, QString expected, bool create) {
  if (staged.isEmpty())
    throw Error("No staged output files");
  auto paths = staged.keys();
  paths.append(remove);
  const QString dir = QFileInfo(paths.first()).absolutePath();
  if (!QDir().mkpath(dir))
    throw Error("Cannot create output directory " + dir);
  Lock lock(dir, true);
  if (!project.isEmpty())
    manifest(project);
  if (!expected.isEmpty() &&
      (!QFileInfo::exists(paths.first()) || fileDigest(paths.first()) != expected))
    throw Error("File changed since it was read: " + paths.first());
  QTemporaryDir transaction(dir + "/.ghostcell-publish-XXXXXX");
  if (!transaction.isValid())
    throw Error("Cannot stage output in " + dir);
  QMap<QString, QString> backups, replacements;
  for (int i = 0; i < paths.size(); ++i) {
    auto path = paths[i];
    QFileInfo info(path);
    if (info.absolutePath() != dir)
      throw Error("Output batch spans multiple directories");
    if (info.exists() || info.isSymLink()) {
      if (create || !info.isFile() || info.isSymLink())
        throw Error("Cannot replace output " + path);
      auto backup = transaction.filePath("backup-" + QString::number(i));
      if (::link(QFile::encodeName(path), QFile::encodeName(backup)))
        throw Error("Cannot back up " + path);
      backups[path] = backup;
    }
    if (!staged.contains(path))
      continue;
    auto temp = transaction.filePath("new-" + QString::number(i));
    if (!QFile::copy(staged[path], temp) ||
        (info.exists() && !QFile::setPermissions(temp, info.permissions())))
      throw Error("Cannot stage replacement for " + path);
    QFile file(temp);
    if (!file.open(QIODevice::ReadOnly) || ::fsync(file.handle()))
      throw Error("Cannot sync replacement for " + path);
    replacements[path] = temp;
  }
  QStringList changed;
  try {
    for (const auto &path : paths) {
      if (replacements.contains(path)) {
        auto from = QFile::encodeName(replacements[path]), to = QFile::encodeName(path);
        if (create ? ::link(from, to) : ::rename(from, to))
          throw Error("Cannot publish " + path);
      } else if (!backups.contains(path))
        continue;
      else if (!QFile::remove(path))
        throw Error("Cannot remove stale " + path);
      changed << path;
    }
    lock.sync();
    record(project, operation, staged.keys());
  } catch (...) {
    for (const auto &path : changed) {
      if (backups.contains(path)) {
        if (::rename(QFile::encodeName(backups[path]), QFile::encodeName(path))) {
          transaction.setAutoRemove(false);
          throw Error("Rollback failed; backups retained in " + transaction.path());
        }
      } else if (!QFile::remove(path))
        throw Error("Cannot roll back " + path);
    }
    throw;
  }
}
static Object snapshot(QString root) {
  auto m = manifest(root), s = state(root);
  Object files;
  auto names = s["artifacts"].toObject().keys();
  for (auto p : m["tracked_files"].toArray())
    names << p.toString();
  names.removeDuplicates();
  for (auto p : names)
    files[p] = artifact(QDir(root).absoluteFilePath(p));
  return {{"schema", "ghostcell-project-status-v1"},
          {"project", absolute(root)},
          {"project_id", m["project_id"]},
          {"revision", s["revision"]},
          {"last_operation", s.value("last_operation")},
          {"updated_at", s.value("updated_at")},
          {"files", files}};
}
static Options parse(QStringList args, QString valueKeys, QString boolKeys, int positionCount) {
  Options o;
  auto vals = valueKeys.split(' ', Qt::SkipEmptyParts);
  auto flags = boolKeys.split(' ', Qt::SkipEmptyParts);
  while (!args.isEmpty()) {
    QString s = args.takeFirst();
    if (!s.startsWith("--")) {
      o.positional << s;
      continue;
    }
    auto key = s.mid(2).section('=', 0, 0);
    if (flags.contains(key) && !s.contains('=')) {
      o.values[key] << "true";
      continue;
    }
    if (!vals.contains(key))
      throw Error("Unknown option " + s);
    if (s.contains('='))
      o.values[key] << s.mid(s.indexOf('=') + 1);
    else if (args.isEmpty() || args.first().startsWith("--"))
      throw Error("Missing value for " + s);
    else
      o.values[key] << args.takeFirst();
  }
  if (o.positional.size() != positionCount)
    throw Error("Expected " + QString::number(positionCount) + " positional argument(s)");
  return o;
}
Result dispatch(QStringList args) {
  static const bool initialized = (loadResources(), true);
  Q_UNUSED(initialized);
  const QString help =
      "ghostcell gui [LEF|report.json] [--session NAME]\n"
      "ghostcell --session NAME <command>  |  ghostcell gen all|lib|lef --rtl FILE --tech-lef FILE "
      "(--pdk NAME | --pdk-profile FILE) [--out-dir DIR]\n"
      "ghostcell validate --rtl FILE --tech-lef FILE (--pdk NAME | --pdk-profile FILE) [--lef "
      "FILE] [--lib FILE] [--supply-map FILE]\n"
      "ghostcell compare lef REFERENCE CANDIDATE [--macro NAME] [--include-power] "
      "[--fail-on-difference] [--out-dir DIR] [--eco-layer NAME=ID ...]\n"
      "ghostcell compare lib REFERENCE CANDIDATE [--cell NAME] [--fail-on-difference] [--out-dir "
      "DIR]\n"
      "ghostcell lef read FILE  |  lef write FILE --content-file FILE (--create | "
      "--expected-sha256 HASH)\n"
      "ghostcell project init DIR --id ID [--track FILE ...]  |  project status|watch DIR\n"
      "ghostcell version | capabilities\n";
  if (args.isEmpty() || args.contains("--help") || args.first() == "help")
    return {help};
  auto cmd = args.takeFirst();
  if (cmd == "version" || cmd == "capabilities") {
    parse(args, {}, "json", 0);
    Object obj{{"version", GHOSTCELL_VERSION}};
    if (cmd == "version") {
      obj["schema"] = "ghostcell-build-info-v1";
      obj["build_kind"] = "native-cpp";
      obj["target"] = QSysInfo::currentCpuArchitecture();
      obj["compare_schemas"] =
          Array{"ghostcell-lef-compare-v1", "ghostcell-lib-interface-compare-v1"};
      obj["project_schemas"] = Array{"ghostcell-project-v1"};
    } else {
      obj["schema"] = "ghostcell-capabilities-v1";
      obj["bundled_profiles"] = Array{"gf180", "sky130", "sg13g2"};
      obj["optional_tools"] = Object{{"klayout", !klayoutTool().isEmpty()},
                                     {"yosys", !QStandardPaths::findExecutable("yosys").isEmpty()}};
      obj["commands"] = Object{{"generate", true},    {"validate", true},
                               {"compare_lef", true}, {"compare_lib_interface", true},
                               {"lef_read", true},    {"lef_write", true},
                               {"gui", true}};
    }
    return {json(obj)};
  }
  QString sub;
  if (cmd != "validate" && !args.isEmpty())
    sub = args.takeFirst();
  if (cmd == "gen" || cmd == "validate") {
    if (cmd == "gen" && sub != "all" && sub != "lib" && sub != "lef")
      throw Error("Unknown generation mode " + sub);
    QString values = "rtl tech-lef pdk pdk-profile module supply-map rtl-supply",
            flags = "with-klayout with-yosys";
    if (cmd == "validate") {
      values += " lef lib supply-alias";
      flags += " strict-bounds";
    } else {
      values += " max-related-pins-per-output out-dir project";
      flags += " no-validate";
      if (sub != "lib")
        values += " outline pin-pitch pin-order side-layer";
      if (sub != "lef")
        values += " ref-lib donor-cell donor-output-pin";
    }
    auto o = parse(args, values, flags, 0);
    return generate(cmd == "validate" ? cmd : sub, o);
  }
  if (cmd == "compare" && sub == "lib")
    return compareLiberty(parse(args, "cell out-dir project", "fail-on-difference", 2));
  if (cmd == "compare" && sub == "lef")
    return compare(
        parse(args, "out-dir project macro eco-layer", "include-power fail-on-difference", 2));
  if (cmd == "lef" && sub == "read") {
    auto o = parse(args, {}, {}, 1);
    return {json(readDocument(o.positional.first())), absolute(o.positional.first())};
  }
  if (cmd == "lef" && sub == "write") {
    auto o = parse(args, "content-file expected-sha256 project", "create", 1);
    if (o.has("create") == o.has("expected-sha256"))
      throw Error("Select --create or --expected-sha256");
    auto p = o.positional.first();
    auto result = saveDocument(p, readBytes(o.require("content-file")), o.get("expected-sha256"),
                               o.has("create"), o.get("project"));
    return {json(result), absolute(p)};
  }
  if (cmd == "project" && (sub == "init" || sub == "status")) {
    auto o = parse(args, sub == "init" ? "id track" : "", "", 1);
    auto root = absolute(o.positional.first());
    if (sub == "init") {
      auto id = o.require("id");
      if (id.trimmed().isEmpty())
        throw Error("Project ID cannot be blank");
      auto d = root + "/.ghostcell";
      QDir().mkpath(d);
      Lock lock(d + "/state.lock");
      if (QFileInfo::exists(d + "/project.json"))
        throw Error("Project already exists");
      QStringList paths;
      for (auto p : o.values.value("track"))
        paths << displayPath(root, p);
      paths.removeDuplicates();
      paths.sort();
      writeBytes(d + "/state.json", json(Object{{"schema", "ghostcell-project-state-v1"},
                                                {"revision", 0},
                                                {"last_operation", QJsonValue()},
                                                {"updated_at", QJsonValue()},
                                                {"artifacts", Object{}}})
                                        .toUtf8());
      writeBytes(d + "/project.json", json(Object{{"schema", "ghostcell-project-v1"},
                                                  {"project_id", id},
                                                  {"tracked_files", Array::fromStringList(paths)}})
                                          .toUtf8());
    }
    return {json(snapshot(root))};
  }
  throw Error("Unknown command: " + cmd + " " + sub);
}
} // namespace gc
