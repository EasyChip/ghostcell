#include "window.h"
#include <QApplication>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTextStream>
#include <QThread>
#include <cstdio>

using namespace gc;
static QString socketPath(QString name) {
  if (!QRegularExpression("^[A-Za-z0-9_-]{1,48}$").match(name).hasMatch())
    throw Error("Invalid session name");
  auto dir = QStandardPaths::writableLocation(QStandardPaths::RuntimeLocation);
  if (dir.isEmpty())
    throw Error("No per-user runtime directory");
  return QDir(dir).filePath("ghostcell-" + name);
}
static Result remote(QString name, QStringList args) {
  QLocalSocket socket;
  socket.connectToServer(socketPath(name));
  if (!socket.waitForConnected(3000))
    throw Error("Cannot connect to GhostCell session " + name);
  Object request{{"args", Array::fromStringList(args)}, {"cwd", QDir::currentPath()}};
  socket.write(json(request).toUtf8());
  socket.flush();
  QByteArray reply;
  while (!reply.contains('\n')) {
    if (!socket.bytesAvailable() && !socket.waitForReadyRead(150000))
      throw Error("Session disconnected or timed out");
    reply += socket.readAll();
  }
  auto doc = QJsonDocument::fromJson(reply);
  if (!doc.isObject() || !doc.object().contains("code"))
    throw Error("Invalid session reply");
  auto o = doc.object();
  return {o["output"].toString(), {}, o["code"].toInt()};
}
static void listen(QLocalServer &server, Window &window) {
  QObject::connect(&server, &QLocalServer::newConnection, &window, [&] {
    while (auto *socket = server.nextPendingConnection()) {
      QObject::connect(socket, &QLocalSocket::disconnected, socket, &QObject::deleteLater);
      auto receive = [socket, &window] {
        if (!socket->canReadLine())
          return;
        auto req = QJsonDocument::fromJson(socket->readLine()).object();
        auto previous = QDir::currentPath();
        Result r;
        try {
          if (!req["args"].isArray() || !QDir::setCurrent(req["cwd"].toString()))
            throw Error("Invalid session request");
          QStringList words;
          for (auto v : req["args"].toArray())
            words << v.toString();
          r = window.execute(words);
        } catch (const std::exception &e) {
          window.reportError(QString::fromUtf8(e.what()));
          r = {QString::fromUtf8(e.what()) + "\n", {}, 1};
        }
        QDir::setCurrent(previous);
        socket->write(json(Object{{"output", r.output}, {"code", r.code}}).toUtf8());
        socket->disconnectFromServer();
      };
      QObject::connect(socket, &QLocalSocket::readyRead, socket, receive);
      receive();
    }
  });
}
static int watch(QStringList args) {
  if (args.size() != 3 && args.size() != 5)
    throw Error("Usage: project watch DIR [--interval SECONDS]");
  double interval = .5;
  if (args.size() == 5) {
    bool ok;
    interval = args[4].toDouble(&ok);
    if (args[3] != "--interval" || !ok || !(interval > 0 && interval <= 86400))
      throw Error("Invalid interval");
  }
  QString last;
  while (true) {
    auto text = dispatch({"project", "status", args[2]}).output;
    if (text != last) {
      QTextStream(stdout) << text << Qt::flush;
      last = text;
    }
    QThread::msleep(std::max(1, int(interval * 1000)));
  }
}
int main(int argc, char **argv) {
  try {
    QStringList args;
    for (int i = 1; i < argc; i++)
      args << QString::fromLocal8Bit(argv[i]);
    QString session;
    int pos = args.indexOf("--session");
    if (pos >= 0) {
      if (pos + 1 >= args.size())
        throw Error("--session needs a name");
      session = args.takeAt(pos + 1);
      args.removeAt(pos);
    }
    bool gui = args.isEmpty() || args.value(0) == "gui" || args.value(0) == "-gui" ||
               args.value(0) == "--gui" || QFileInfo(argv[0]).fileName() == "ghostcell-viewer";
    if (gui) {
      QApplication app(argc, argv);
      app.setApplicationName("GhostCell");
      if (!args.isEmpty() &&
          (args.first() == "gui" || args.first() == "--gui" || args.first() == "-gui"))
        args.removeFirst();
      if (args.size() > 1)
        throw Error("Usage: ghostcell gui [FILE] [--session NAME]");
      if (session.isEmpty())
        session = "default";
      auto endpoint = socketPath(session);
      QLockFile lock(endpoint + ".lock");
      if (!lock.tryLock(0)) {
        auto r = remote(session, args.isEmpty() ? QStringList{"ui", "raise"}
                                                : QStringList{"ui", "open", args.first()});
        QTextStream(stdout) << r.output;
        return r.code;
      }
      QLocalServer::removeServer(endpoint);
      QLocalServer server;
      server.setSocketOptions(QLocalServer::UserAccessOption);
      if (!server.listen(endpoint))
        throw Error(server.errorString());
      Window window(session);
      listen(server, window);
      if (!args.isEmpty())
        window.load(args.first());
      window.show();
      window.attachTerminal();
      return app.exec();
    }
    QCoreApplication app(argc, argv);
    if (session.isEmpty() && args.mid(0, 2) == QStringList{"project", "watch"})
      return watch(args);
    auto result = session.isEmpty() ? dispatch(args) : remote(session, args);
    QTextStream(result.code ? stderr : stdout) << result.output;
    return result.code;
  } catch (const std::exception &e) {
    QTextStream(stderr) << "error: " << e.what() << "\n";
    return 1;
  }
}
