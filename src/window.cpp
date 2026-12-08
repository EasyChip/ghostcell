#include "window.h"
#include "comparison.h"
#include "editor.h"
#include "workflows.h"
#include <QtWidgets>
#include <iostream>
#include <tcl.h>
#include <unistd.h>

namespace gc {
namespace {
void applyDesktopTheme() {
  QApplication::setStyle("Fusion");
  QPalette palette;
  palette.setColor(QPalette::Window, QColor("#141414"));
  palette.setColor(QPalette::WindowText, QColor("#f2f2f2"));
  palette.setColor(QPalette::Base, QColor("#0b0b0b"));
  palette.setColor(QPalette::AlternateBase, QColor("#191919"));
  palette.setColor(QPalette::Text, QColor("#f2f2f2"));
  palette.setColor(QPalette::Button, QColor("#1e1e1e"));
  palette.setColor(QPalette::ButtonText, QColor("#f2f2f2"));
  palette.setColor(QPalette::Highlight, QColor("#d4d4d4"));
  palette.setColor(QPalette::HighlightedText, QColor("#0b0b0b"));
  palette.setColor(QPalette::PlaceholderText, QColor("#a3a3a3"));
  palette.setColor(QPalette::ToolTipBase, QColor("#f2f2f2"));
  palette.setColor(QPalette::ToolTipText, QColor("#141414"));
  for (auto role : {QPalette::Text, QPalette::ButtonText, QPalette::WindowText})
    palette.setColor(QPalette::Disabled, role, QColor("#8c8c8c"));
  QApplication::setPalette(palette);
  QFontDatabase::addApplicationFont(":/archivo.ttf");
  QFontDatabase::addApplicationFont(":/plex-mono.ttf");
  QApplication::setFont(QFont("Archivo", 10));
  QFile css(":/desktop.qss");
  if (css.open(QIODevice::ReadOnly))
    qApp->setStyleSheet(QString::fromUtf8(css.readAll()));
}

struct Span {
  int start = -1, length = 0;
};
Span blockSpan(const QString &text, QString kind, QString name, int from = 0) {
  auto token =
      "(?:" + QRegularExpression::escape(name) + "|\"" + QRegularExpression::escape(name) + "\")";
  QRegularExpression re("^[ \\t]*" + kind + "[ \\t]+" + token +
                            "[ \\t]*\\r?$.*?^[ \\t]*END[ \\t]+" + token + "[ \\t]*\\r?$",
                        QRegularExpression::MultilineOption |
                            QRegularExpression::DotMatchesEverythingOption);
  auto m = re.match(text, from);
  return {m.capturedStart(), m.capturedLength()};
}
int tclCommand(ClientData data, Tcl_Interp *interp, int count, Tcl_Obj *const values[]) {
  QStringList args;
  for (int i = 0; i < count; i++)
    args << QString::fromUtf8(Tcl_GetString(values[i]));
  if (args.first() == "gc")
    args.removeFirst();
  try {
    auto r = static_cast<Window *>(data)->execute(args);
    auto bytes = r.output.trimmed().toUtf8();
    Tcl_SetObjResult(interp, Tcl_NewStringObj(bytes.data(), bytes.size()));
    return r.code ? TCL_ERROR : TCL_OK;
  } catch (const std::exception &e) {
    Tcl_SetObjResult(interp, Tcl_NewStringObj(e.what(), -1));
    return TCL_ERROR;
  }
}
} // namespace
Window::Window(QString session) : interp_(Tcl_CreateInterp()) {
  applyDesktopTheme();
  setWindowTitle("GhostCell · " + session);
  resize(1280, 840);
  setDockNestingEnabled(true);
  setWindowIcon(QIcon(":/icon.svg"));
  buildUi();
  if (Tcl_Init(interp_) != TCL_OK)
    throw Error(QString::fromUtf8(Tcl_GetStringResult(interp_)));
  for (auto name :
       {"gc", "gen", "compare", "validate", "lef", "project", "ui", "capabilities", "version"})
    Tcl_CreateObjCommand(interp_, name, tclCommand, this, nullptr);
  connect(command_, &QLineEdit::returnPressed, this, [this] {
    auto input = command_->text();
    if (input.isEmpty())
      return;
    command_->clear();
    log("% " + input);
    log(evaluate(input.toUtf8()).output);
  });
  connect(&refresh_, &QTimer::timeout, this, [this] { invoke([this] { refreshFiles(); }); });
  refresh_.setSingleShot(true);
  auto changed = [this] { refresh_.start(60); };
  connect(&watcher_, &QFileSystemWatcher::fileChanged, this, changed);
  connect(&watcher_, &QFileSystemWatcher::directoryChanged, this, changed);
  preview_.setSingleShot(true);
  connect(&preview_, &QTimer::timeout, this, [this] { invoke([this] { updatePreview(); }); });
  log("Tcl console · session " + session + "\nTerminal: ghostcell --session " + session +
      " ui status");
  auto sessionName = new QLabel("Session · " + session);
  sessionName->setTextFormat(Qt::PlainText);
  sessionName->setToolTip("Control this window with ghostcell --session " + session);
  statusBar()->addPermanentWidget(sessionName);
  updateWorkspace();
}
Result Window::evaluate(const QByteArray &script) {
  int status = Tcl_EvalEx(interp_, script.constData(), script.size(), TCL_EVAL_GLOBAL);
  return {QString::fromUtf8(Tcl_GetStringResult(interp_)), {}, status == TCL_OK ? 0 : 1};
}
void Window::attachTerminal() {
  if (!::isatty(STDIN_FILENO))
    return;
  auto notifier = new QSocketNotifier(STDIN_FILENO, QSocketNotifier::Read, this);
  std::cout << "ghostcell> " << std::flush;
  connect(notifier, &QSocketNotifier::activated, this,
          [this, notifier, script = QByteArray{}](int) mutable {
            std::string line;
            if (!std::getline(std::cin, line)) {
              notifier->setEnabled(false);
              return;
            }
            script += QByteArray::fromStdString(line) + '\n';
            if (!Tcl_CommandComplete(script.constData())) {
              std::cout << "... " << std::flush;
              return;
            }
            log("% " + QString::fromUtf8(script).trimmed());
            auto result = evaluate(script);
            script.clear();
            if (!result.output.isEmpty()) {
              log(result.output);
              (result.code ? std::cerr : std::cout) << result.output.toStdString() << std::endl;
            }
            std::cout << "ghostcell> " << std::flush;
          });
}
Window::~Window() { Tcl_DeleteInterp(interp_); }
void Window::log(QString s) {
  if (!s.trimmed().isEmpty())
    output_->appendPlainText(s.trimmed());
}
void Window::invoke(std::function<void()> action) {
  try {
    action();
  } catch (const std::exception &e) {
    reportError(e.what());
  }
}
void Window::reportError(const QString &message) {
  log(message);
  statusBar()->showMessage(message);
}
void Window::buildUi() {
  auto toolbar = addToolBar("Design");
  designTools_ = toolbar;
  toolbar->setMovable(false);
  toolbar->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
  auto action = [&](QString label, QStyle::StandardPixmap icon, QKeySequence key,
                    std::function<void()> fn) {
    auto a = toolbar->addAction(style()->standardIcon(icon), label);
    a->setShortcut(key);
    connect(a, &QAction::triggered, this, [this, fn] { invoke(fn); });
    return a;
  };
  auto header = new QWidget(this);
  header->setObjectName("brandHeader");
  auto row = new QHBoxLayout(header);
  row->setContentsMargins(14, 4, 14, 4);
  row->setSpacing(10);
  auto logo = [&](const QString &fileName, const QString &name, QSize size) {
    auto label = new QLabel(header);
    auto pixmap = QIcon(fileName).pixmap(size * devicePixelRatioF());
    pixmap.setDevicePixelRatio(devicePixelRatioF());
    label->setPixmap(pixmap);
    label->setAccessibleName(name);
    row->addWidget(label);
  };
  logo(":/easychip.svg", "EasyChip", QSize(99, 25));
  auto divider = new QFrame(header);
  divider->setObjectName("brandDivider");
  divider->setFixedSize(1, 24);
  row->addWidget(divider);
  logo(":/icon.svg", "GhostCell mascot", QSize(34, 35));
  auto title = new QLabel("GhostCell", header);
  title->setObjectName("productTitle");
  row->addWidget(title);
  auto menu = new QMenuBar(header);
  menu->setNativeMenuBar(false);
  row->addWidget(menu);
  row->addStretch();
  setMenuWidget(header);
  auto file = menu->addMenu("&File");
  auto help = menu->addMenu("&Help");
  for (const auto &manual : {QString("User"), QString("Developer")}) {
    help->addAction(manual + " manual", this, [this, manual] {
      const auto filename = "GhostCell-" + manual + "-Manual.pdf";
      const QDir bin(QCoreApplication::applicationDirPath());
      for (const auto &dir : {bin.filePath("../share/doc/ghostcell"), bin.filePath("../../docs"),
                              QDir::current().filePath("docs")}) {
        const QFileInfo pdf(QDir(dir).filePath(filename));
        if (pdf.isFile() && QDesktopServices::openUrl(QUrl::fromLocalFile(pdf.absoluteFilePath())))
          return;
      }
      statusBar()->showMessage("Could not open " + filename +
                               ". See the manuals linked from the README.");
    });
  }
  auto openAction = action("Open…", QStyle::SP_DialogOpenButton, QKeySequence::Open, [this] {
    auto p = QFileDialog::getOpenFileName(this, "Open LEF or comparison", {},
                                          "Design files (*.lef *.json);;All files (*)");
    if (!p.isEmpty())
      load(p);
  });
  file->addAction(openAction);
  saveAction_ =
      action("Save", QStyle::SP_DialogSaveButton, QKeySequence::Save, [this] { save(false); });
  file->addAction(saveAction_);
  auto as = file->addAction("Save as…");
  as->setShortcut(QKeySequence::SaveAs);
  connect(as, &QAction::triggered, this, [this] { invoke([this] { save(true); }); });
  auto reload = file->addAction("Reload from disk");
  connect(reload, &QAction::triggered, this, [this] {
    if (path_.isEmpty())
      return;
    if (dirty() &&
        QMessageBox::question(this, "Reload LEF", "Discard local edits and reload from disk?") !=
            QMessageBox::Yes)
      return;
    invoke([this] {
      source_->document()->setModified(false);
      load(path_);
    });
  });
  toolbar->addSeparator();
  auto generateAction =
      action("Generate…", QStyle::SP_FileDialogNewFolder, {}, [this] { generateFiles(); });
  auto compareAction =
      action("Compare…", QStyle::SP_FileDialogDetailedView, {}, [this] { compareFiles(); });
  file->addAction(generateAction);
  file->addAction(compareAction);
  auto sample = file->addAction("Open sample comparison", this,
                                [this] { invoke([this] { openExample(); }); });
  propertiesAction_ = action("Macro properties", QStyle::SP_FileDialogContentsView, {}, [this] {
    auto text = editorText();
    auto span = blockSpan(text, "MACRO", macro_->currentText());
    if (span.start < 0)
      throw Error("Open an editable LEF first");
    if (auto edited = propertyDialog(this, text.mid(span.start, span.length), false)) {
      text.replace(span.start, span.length, *edited);
      applySource(text);
    }
  });
  auto layoutTools = new QToolBar("Layout controls");
  overlapAction_ = layoutTools->addAction("Show overlap");
  overlapAction_->setCheckable(true);
  overlapAction_->setChecked(true);
  connect(overlapAction_, &QAction::toggled, this, [this](bool visible) {
    overlapVisible_ = visible;
    draw();
  });
  exitComparison_ = toolbar->addAction("Exit comparison", this, [this] {
    clearReport();
    refreshViews();
  });
  auto fit = layoutTools->addAction(
      "Fit layout", this, [this] { canvas_->fitInView(scene_->sceneRect(), Qt::KeepAspectRatio); });
  fit->setShortcut(QKeySequence("F"));
  auto fitDesign = [this](QString side) {
    auto dims = report_.value("size").toObject().value(side).toArray();
    if (dims.size() == 2) {
      double w = dims[0].toString().toDouble(), h = dims[1].toString().toDouble();
      views_->setCurrentIndex(0);
      canvas_->fitInView(QRectF(0, -h, w, h), Qt::KeepAspectRatio);
    }
  };
  auto view = menu->addMenu("&View");
  view->addAction("Fit reference outline", this, [fitDesign] { fitDesign("reference"); });
  view->addAction("Fit candidate outline", this, [fitDesign] { fitDesign("compare"); });
  zoomAction_ = layoutTools->addAction("Zoom to pin", this, [this] { zoomPin(); });
  auto layers = new QToolButton;
  layers->setText("Layers");
  layers->setPopupMode(QToolButton::InstantPopup);
  layersMenu_ = new QMenu(layers);
  layers->setMenu(layersMenu_);
  layoutTools->addWidget(layers);
  obsAction_ = layoutTools->addAction("Obstructions");
  obsAction_->setCheckable(true);
  obsAction_->setChecked(true);
  connect(obsAction_, &QAction::toggled, this, [this](bool on) {
    invoke([&] {
      if (on && !obsParsed_) {
        macros_ = parseLef(editorText());
        obsParsed_ = true;
      }
      draw();
    });
  });
  auto dock = [this](QString title, QWidget *widget, Qt::DockWidgetArea area) {
    auto d = new QDockWidget(title, this);
    d->setObjectName(title);
    d->setWidget(widget);
    addDockWidget(area, d);
    return d;
  };
  auto nav = new QWidget;
  auto layout = new QVBoxLayout(nav);
  macro_ = new QComboBox;
  pins_ = new QTreeWidget;
  pins_->setHeaderLabels({"Pin", "Direction", "Use"});
  pins_->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
  pins_->setRootIsDecorated(false);
  pins_->setAlternatingRowColors(true);
  layout->addWidget(new QLabel("Macro"));
  layout->addWidget(macro_);
  pinFilter_ = new QLineEdit;
  pinFilter_->setPlaceholderText("Find a pin…");
  pinFilter_->setAccessibleName("Find a pin");
  pinFilter_->setClearButtonEnabled(true);
  layout->addWidget(pinFilter_);
  pinCount_ = new QLabel;
  layout->addWidget(pinCount_);
  connect(pinFilter_, &QLineEdit::textChanged, this, [this] { filterPins(); });
  layout->addWidget(pins_);
  auto controls = new QHBoxLayout;
  pinControls_ = new QWidget;
  pinControls_->setLayout(controls);
  layout->addWidget(pinControls_);
  for (QString name : {"Add", "Edit", "Delete"}) {
    auto b = new QPushButton(name);
    if (name == "Edit")
      editPin_ = b;
    if (name == "Delete")
      deletePin_ = b;
    controls->addWidget(b);
    connect(b, &QPushButton::clicked, this, [this, name] {
      invoke([&] {
        if (name == "Delete")
          deletePin();
        else
          editPin(name == "Add");
      });
    });
  }
  pins_->header()->setStretchLastSection(false);
  nav->setMinimumWidth(270);
  pinDock_ = dock("Macro and pins", nav, Qt::LeftDockWidgetArea);
  pinDock_->setFeatures(QDockWidget::NoDockWidgetFeatures);
  views_ = new QTabWidget;
  pages_ = new QStackedWidget;
  setCentralWidget(pages_);
  auto start = new QWidget;
  auto center = new QGridLayout(start);
  auto panel = new QWidget;
  panel->setMaximumWidth(640);
  auto launch = new QVBoxLayout(panel);
  launch->setSpacing(10);
  auto heading = new QLabel("Open a design");
  heading->setObjectName("startTitle");
  launch->addWidget(heading);
  auto task = [&](QString label, QString description, QAction *action) {
    auto button = new QPushButton(label);
    button->setObjectName("startAction");
    button->setMinimumWidth(180);
    connect(button, &QPushButton::clicked, action, &QAction::trigger);
    auto line = new QHBoxLayout;
    line->setSpacing(16);
    line->addWidget(button);
    auto hint = new QLabel(description);
    hint->setWordWrap(true);
    line->addWidget(hint, 1);
    launch->addLayout(line);
  };
  task("Open file…", "Inspect a macro LEF or reopen a comparison report.", openAction);
  task("Compare files…", "Review changes between two LEFs or two Liberty interfaces.",
       compareAction);
  task("Generate abstracts…", "Create LEF and Liberty files from SystemVerilog.", generateAction);
  launch->addSpacing(10);
  auto example = new QPushButton("Explore a sample comparison  →");
  example->setObjectName("sampleAction");
  connect(example, &QPushButton::clicked, sample, &QAction::trigger);
  launch->addWidget(example, 0, Qt::AlignLeft);
  center->addWidget(panel, 0, 0, Qt::AlignCenter);
  pages_->addWidget(start);
  auto workspace = new QWidget;
  auto work = new QVBoxLayout(workspace);
  work->setContentsMargins(8, 4, 8, 4);
  document_ = new QLabel;
  document_->setTextFormat(Qt::PlainText);
  document_->setWordWrap(true);
  document_->setObjectName("documentContext");
  work->addWidget(document_);
  work->addWidget(views_);
  pages_->addWidget(workspace);
  scene_ = new QGraphicsScene(this);
  canvas_ = new QGraphicsView(scene_);
  canvas_->viewport()->installEventFilter(this);
  canvas_->setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
  canvas_->setRenderHint(QPainter::Antialiasing);
  canvas_->setDragMode(QGraphicsView::ScrollHandDrag);
  canvas_->setBackgroundBrush(QColor("#0b0b0b"));
  auto layoutPage = new QWidget;
  auto stack = new QVBoxLayout(layoutPage);
  stack->setContentsMargins(0, 0, 0, 0);
  overlayLegend_ = new QLabel("<span style='color:#68cbd4'>━ Reference</span>   <span "
                              "style='color:#ffac67'>┄ Candidate</span>");
  overlayLegend_->hide();
  stack->addWidget(layoutTools);
  stack->addWidget(overlayLegend_);
  stack->addWidget(canvas_);
  views_->addTab(layoutPage, "Layout");
  source_ = new QPlainTextEdit;
  source_->setLineWrapMode(QPlainTextEdit::NoWrap);
  source_->setFont(QFont("IBM Plex Mono", 10));
  source_->setReadOnly(true);
  views_->addTab(source_, "LEF source");

  connect(source_, &QPlainTextEdit::textChanged, this, [this] { preview_.start(150); });
  comparison_ = new ComparisonView([this](QString pin) {
    if (report_["schema"] == "ghostcell-lib-interface-compare-v1")
      return;
    macro_->setCurrentText(report_["macro"].toString());
    views_->setCurrentIndex(0);
    if (pin != "-" && !pins_->findItems(pin, Qt::MatchExactly).isEmpty()) {
      select(pin);
      zoomPin();
    }
  });
  views_->addTab(comparison_, "Comparison");
  auto console = new QWidget;
  auto box = new QVBoxLayout(console);
  output_ = new QPlainTextEdit;
  output_->setReadOnly(true);
  output_->setMaximumBlockCount(3000);
  output_->setFont(source_->font());
  command_ = new QLineEdit;
  command_->setPlaceholderText("Tcl command, e.g. gc help");
  box->addWidget(output_);
  box->addWidget(command_);
  output_->setObjectName("consoleOutput");
  command_->setFont(source_->font());
  auto consoleDock = dock("Command console", console, Qt::BottomDockWidgetArea);
  view->addAction(consoleDock->toggleViewAction());
  consoleDock->toggleViewAction()->setShortcut(QKeySequence("Ctrl+`"));
  consoleDock->hide();
  connect(source_->document(), &QTextDocument::modificationChanged, this,
          [this] { updateWorkspace(); });
  connect(views_, &QTabWidget::currentChanged, this, [this] {
    if (views_->currentWidget() == source_)
      populateSource();
    updateWorkspace();
  });
  overlapAction_->setVisible(false);
  exitComparison_->setVisible(false);
  connect(macro_, &QComboBox::currentTextChanged, this, [this] { draw(); });
  connect(pins_, &QTreeWidget::currentItemChanged, this, [this](auto item, auto) {
    if (item && item->text(0) != selected_)
      select(item->text(0));
  });
  connect(pins_, &QTreeWidget::itemDoubleClicked, this, [this](auto, int) {
    views_->setCurrentIndex(0);
    zoomPin();
  });
}
bool Window::dirty() const { return source_->document()->isModified(); }
QString Window::editorText() const { return sourceDeferred_ ? original_ : source_->toPlainText(); }
void Window::populateSource() {
  if (!sourceDeferred_)
    return;
  QSignalBlocker blocker(source_);
  source_->setPlainText(original_);
  source_->document()->setModified(false);
  sourceDeferred_ = false;
}
QString Window::currentText() const {
  auto s = editorText();
  if (crlf_)
    s.replace("\n", "\r\n");
  return s;
}
void Window::requireClean(QString target) {
  if (dirty() && target != path_)
    throw Error("Save the edited LEF or reload it before opening another document");
}
void Window::load(QString path) {
  path = absolute(path);
  if (path.endsWith(".json", Qt::CaseInsensitive)) {
    showReport(path);
    return;
  }
  requireClean(path);
  if (path == path_ && dirty())
    throw Error("The LEF has unsaved edits");
  Object parsed;
  auto doc = readDocument(path, &parsed);
  QString text = doc["content"].toString();
  selected_.clear();
  pinFilter_->clear();
  path_ = path;
  hash_ = doc["sha256"].toString();
  original_ = text;
  crlf_ = text.contains("\r\n");
  conflict_ = false;
  preview_.stop();
  sourceDeferred_ = text.size() > largeLefBytes;
  {
    QSignalBlocker blocker(source_);
    source_->setPlainText(sourceDeferred_ ? QString() : text);
  }
  obsParsed_ = text.toUtf8().size() <= largeLefBytes;
  {
    QSignalBlocker blocker(obsAction_);
    obsAction_->setChecked(obsParsed_);
  }
  macros_ = std::move(parsed);
  source_->document()->setModified(false);
  source_->setReadOnly(false);
  clearReport();
  refreshViews();
  views_->setCurrentIndex(0);
  statusBar()->showMessage("Opened " + QFileInfo(path_).fileName());
  setWindowFilePath(path_);
}
void Window::applySource(QString text) {
  if (!report_.isEmpty())
    throw Error("Comparison reference is read-only. Open a working copy to edit.");
  populateSource();
  QTextCursor c(source_->document());
  c.beginEditBlock();
  c.select(QTextCursor::Document);
  c.insertText(text);
  c.endEditBlock();
  source_->document()->setModified(true);
  updatePreview();
}
void Window::updatePreview() {
  if (dirty() && !report_.isEmpty())
    clearReport();
  preview_.stop();
  obsParsed_ = obsAction_->isChecked();
  macros_ = parseLef(editorText(), obsParsed_);
  refreshViews();
}
void Window::refreshViews() {
  watchDocuments();
  QString old = macro_->currentText();
  QStringList names = macros_.keys();
  if (!report_.isEmpty() && !names.contains(report_["macro"].toString()))
    names << report_["macro"].toString();
  {
    QSignalBlocker block(macro_);
    macro_->clear();
    macro_->addItems(names);
    if (names.contains(old))
      macro_->setCurrentText(old);
  }
  draw();
}
bool Window::eventFilter(QObject *watched, QEvent *event) {
  if (watched == canvas_->viewport()) {
    if (event->type() == QEvent::Wheel) {
      auto wheel = static_cast<QWheelEvent *>(event);
      double factor = wheel->angleDelta().y() > 0 ? 1.25 : .8;
      if (wheel->angleDelta().y())
        canvas_->scale(factor, factor);
      return true;
    }
    if (event->type() == QEvent::MouseButtonPress) {
      auto mouse = static_cast<QMouseEvent *>(event);
      if (mouse->button() == Qt::LeftButton)
        for (auto item : canvas_->items(mouse->pos())) {
          auto pin = item->data(0).toString();
          if (!pin.isEmpty()) {
            select(pin);
            zoomPin();
            break;
          }
        }
    }
  }
  return QMainWindow::eventFilter(watched, event);
}
void Window::draw() {
  pinShapes_.clear();
  scene_->clear();
  QSignalBlocker blockPins(pins_);
  pins_->clear();
  QString name = macro_->currentText();
  bool comparison =
      report_.value("schema") == "ghostcell-lef-compare-v1" && report_.value("macro") == name;
  overlapAction_->setVisible(comparison);
  overlayLegend_->setVisible(comparison);
  auto design = macros_.value(name).toObject();
  auto size = design["size"].toArray();
  Object ref = design["pins"].toObject(), candidate;
  if (comparison) {
    auto pair = report_["pins"].toObject();
    ref = pair["reference"].toObject();
    candidate = pair["compare"].toObject();
    size = report_["size"].toObject()["reference"].toArray();
  }
  double w = size.at(0).toString().toDouble(), h = size.at(1).toString().toDouble();
  if (w > 0 && h > 0)
    scene_->addRect(0, -h, w, h, QPen(QColor("#a3a3a3"), 0), QBrush(QColor("#1e1e1e")));
  if (comparison) {
    auto sizes = report_["size"].toObject();
    auto cmp = sizes["compare"].toArray();
    if (!sizes["match"].toBool() && cmp.size() == 2)
      scene_->addRect(0, -cmp[1].toString().toDouble(), cmp[0].toString().toDouble(),
                      cmp[1].toString().toDouble(), QPen(QColor("#ffac67"), 0, Qt::DashLine));
    auto overlap = report_["overlap"].toObject();
    if (overlapVisible_)
      for (QString side : {"reference", "compare"})
        for (auto item : overlap[side].toArray()) {
          auto r = item.toArray();
          double x = r[0].toString().toDouble(), y = r[1].toString().toDouble(),
                 right = r[2].toString().toDouble(), top = r[3].toString().toDouble();
          scene_->addRect(
              x, -top, right - x, top - y,
              QPen(side == "reference" ? QColor("#68cbd4") : QColor("#ffac67"), 0, Qt::DotLine));
        }
  }
  auto drawShape = [&](const Object &g, QPen pen, QBrush brush) -> QAbstractGraphicsShapeItem * {
    if (g.contains("polygon")) {
      QPolygonF polygon;
      for (auto vertex : g["polygon"].toArray()) {
        auto p = vertex.toArray();
        polygon << QPointF(p.at(0).toString().toDouble(), -p.at(1).toString().toDouble());
      }
      return scene_->addPolygon(polygon, pen, brush);
    }
    auto r = g["rect"].toArray();
    double x = r.at(0).toString().toDouble(), y = r.at(1).toString().toDouble(),
           right = r.at(2).toString().toDouble(), top = r.at(3).toString().toDouble();
    return scene_->addRect(x, -top, right - x, top - y, pen, brush);
  };
  QMap<QString, QList<QGraphicsItem *>> layerItems;
  QMap<QString, QColor> colors;
  auto layerColor = [&](QString layer) {
    if (!colors.contains(layer)) {
      int hue = (187 + 137 * colors.size()) % 360;
      colors[layer] = QColor::fromHsv(hue, 155, 230);
    }
    return colors.value(layer);
  };
  if (obsAction_->isChecked()) {
    QMap<QString, QPainterPath> paths;
    for (auto obstruction : design["obstructions"].toArray()) {
      auto g = obstruction.toObject();
      auto layer = g["layer"].toString();
      auto &path = paths[layer];
      if (g.contains("polygon")) {
        QPolygonF polygon;
        for (auto v : g["polygon"].toArray()) {
          auto p = v.toArray();
          polygon << QPointF(p[0].toString().toDouble(), -p[1].toString().toDouble());
        }
        path.addPolygon(polygon);
        path.closeSubpath();
      } else {
        auto r = g["rect"].toArray();
        double x = r[0].toString().toDouble(), y = r[1].toString().toDouble(),
               X = r[2].toString().toDouble(), Y = r[3].toString().toDouble();
        path.addRect(x, -Y, X - x, Y - y);
      }
    }
    for (auto i = paths.begin(); i != paths.end(); ++i) {
      auto color = layerColor(i.key());
      color.setAlpha(65);
      i.value().setFillRule(Qt::WindingFill);
      auto item = scene_->addPath(i.value(), Qt::NoPen, QBrush(color, Qt::BDiagPattern));
      layerItems[i.key()] << item;
    }
  }
  QCollator collator(QLocale(QLocale::English));
  collator.setNumericMode(true);
  auto names = ref.keys() + candidate.keys();
  names.removeDuplicates();
  std::sort(names.begin(), names.end(),
            [&](const QString &a, const QString &b) { return collator.compare(a, b) < 0; });
  for (const auto &n : names) {
    auto p = (ref.contains(n) ? ref.value(n) : candidate.value(n)).toObject();
    new QTreeWidgetItem(pins_, {n, p["direction"].toString(), p["use"].toString()});
  }
  auto paint = [&](Object list, bool overlay) {
    for (auto n : list.keys()) {
      auto p = list[n].toObject();
      for (auto item : p["geometry"].toArray()) {
        auto g = item.toObject();
        QString layer = g["layer"].toString();
        auto normal = layerColor(layer);
        QColor color = comparison ? (overlay ? QColor("#ffac67") : QColor("#68cbd4")) : normal;
        auto baseColor = color;
        if (n == selected_)
          color = QColor("#ffe96c");
        QPen pen(color, 0);
        if (overlay)
          pen.setStyle(Qt::DashLine);
        auto rect = drawShape(g, pen, overlay ? Qt::NoBrush : QBrush(color));
        layerItems[layer] << rect;
        pinShapes_[n] << rect;
        bool rail = p["use"] == "POWER" || p["use"] == "GROUND";
        rect->setZValue(n == selected_ ? 4 : rail ? 1 : 2);
        rect->setData(2, rail);
        rect->setData(0, n);
        rect->setData(1, baseColor);
        rect->setToolTip(n + " · " + g["layer"].toString());
      }
    }
  };
  paint(ref, false);
  paint(candidate, true);
  layersMenu_->clear();
  for (auto i = layerItems.begin(); i != layerItems.end(); ++i) {
    QPixmap swatch(12, 12);
    swatch.fill(colors[i.key()]);
    auto action = layersMenu_->addAction(QIcon(swatch), i.key());
    action->setCheckable(true);
    bool visible = !hiddenLayers_.contains(i.key());
    action->setChecked(visible);
    for (auto item : i.value())
      item->setVisible(visible);
    connect(action, &QAction::toggled, this, [this, layer = i.key(), items = i.value()](bool on) {
      if (on)
        hiddenLayers_.remove(layer);
      else
        hiddenLayers_.insert(layer);
      for (auto item : items)
        item->setVisible(on);
    });
  }
  if (!selected_.isEmpty()) {
    auto hits = pins_->findItems(selected_, Qt::MatchExactly);
    if (!hits.isEmpty())
      pins_->setCurrentItem(hits.first());
    else
      selected_.clear();
  }
  filterPins();
  updateWorkspace();
  scene_->setSceneRect(scene_->itemsBoundingRect());
  canvas_->fitInView(scene_->sceneRect(), Qt::KeepAspectRatio);
}
void Window::select(QString name) {
  auto hits = pins_->findItems(name, Qt::MatchExactly);
  if (!name.isEmpty() && hits.isEmpty())
    throw Error("Unknown pin " + name);
  auto highlight = [&](QString pin, bool active) {
    for (auto item : pinShapes_.value(pin)) {
      auto color = active ? QColor("#ffe96c") : item->data(1).value<QColor>();
      auto pen = item->pen();
      pen.setColor(color);
      item->setPen(pen);
      if (item->brush().style() != Qt::NoBrush)
        item->setBrush(color);
      item->setZValue(active ? 4 : item->data(2).toBool() ? 1 : 2);
    }
  };
  highlight(selected_, false);
  selected_ = name;
  highlight(name, true);
  if (!hits.isEmpty()) {
    if (hits.first()->isHidden())
      pinFilter_->clear();
    pins_->setCurrentItem(hits.first());
  }
  editPin_->setEnabled(!name.isEmpty());
  deletePin_->setEnabled(!name.isEmpty());
  zoomAction_->setEnabled(!name.isEmpty());
}
void Window::zoomPin() {
  QRectF box;
  for (auto item : pinShapes_.value(selected_))
    if (item->isVisible())
      box = box.united(item->sceneBoundingRect());
  if (!box.isEmpty())
    canvas_->fitInView(box.adjusted(-box.width(), -box.height(), box.width(), box.height()),
                       Qt::KeepAspectRatio);
}
void Window::save(bool saveAs) {
  if (path_.isEmpty())
    throw Error("Open a LEF first");
  auto dest = path_;
  QString expected = hash_;
  bool create = false;
  if (saveAs) {
    dest = QFileDialog::getSaveFileName(this, "Save LEF as", path_, "LEF (*.lef)");
    if (dest.isEmpty())
      return;
    dest = absolute(dest);
    if (dest != path_) {
      create = !QFileInfo::exists(dest);
      if (!create)
        expected = fileDigest(dest);
    }
  }
  if (!report_.isEmpty() &&
      (dest == path_ || (QFileInfo(dest).exists() && QFileInfo(dest).canonicalFilePath() ==
                                                         QFileInfo(path_).canonicalFilePath())))
    throw Error("Comparison reference is read-only. Save as a different file.");
  if (conflict_ && dest == path_)
    throw Error("The file changed on disk. Use Save as or Reload from disk.");
  auto bytes = (dirty() ? currentText() : original_).toUtf8();
  auto saved = saveDocument(dest, bytes, expected, create);
  path_ = dest;
  original_ = QString::fromUtf8(bytes);
  hash_ = saved["sha256"].toString();
  conflict_ = false;
  source_->document()->setModified(false);
  clearReport();
  updatePreview();
  setWindowFilePath(dest);
  statusBar()->showMessage("Saved " + dest);
}
void Window::watchDocuments() {
  QStringList active = watcher_.files() + watcher_.directories(), wanted;
  for (const auto &file : {path_, reportPath_}) {
    if (file.isEmpty())
      continue;
    wanted << QFileInfo(file).absolutePath();
    if (QFileInfo::exists(file))
      wanted << file;
  }
  wanted.removeDuplicates();
  for (const auto &file : active)
    if (!wanted.contains(file))
      watcher_.removePath(file);
  for (const auto &file : wanted)
    if (!active.contains(file))
      watcher_.addPath(file);
}
void Window::refreshFiles() {
  watchDocuments();
  if (!reportPath_.isEmpty() && !QFileInfo::exists(reportPath_)) {
    auto removed = reportPath_;
    clearReport();
    refreshViews();
    statusBar()->showMessage("Comparison report removed: " + removed);
  }
  if (!path_.isEmpty()) {
    if (!QFileInfo::exists(path_)) {
      conflict_ = true;
      statusBar()->showMessage("LEF removed on disk: " + path_);
    } else if (fileDigest(path_) != hash_) {
      if (dirty()) {
        conflict_ = true;
        statusBar()->showMessage("External edit detected. Save as or reload before saving.");
      } else {
        auto report = reportPath_;
        load(path_);
        if (!report.isEmpty())
          showReport(report);
      }
    }
  }
  updateWorkspace();
  if (!reportPath_.isEmpty() && QFileInfo::exists(reportPath_) &&
      digest(readBytes(reportPath_)) != reportHash_)
    showReport(reportPath_);
}
void Window::clearReport() {
  report_ = {};
  reportPath_.clear();
  comparison_->clear();
}
void Window::showReport(QString path) {
  if (dirty())
    throw Error("Save or reload the edited LEF before opening a comparison report");
  auto bytes = readBytes(path);
  auto report = QJsonDocument::fromJson(bytes).object();
  bool liberty = report["schema"] == "ghostcell-lib-interface-compare-v1";
  if ((!liberty && report["schema"] != "ghostcell-lef-compare-v1") || !report["pins"].isObject() ||
      !report["findings"].isArray())
    throw Error("Invalid comparison report " + path);
  if (report["status"] != (report["findings"].toArray().isEmpty() ? "PASS" : "FAIL") ||
      !report["pins"].toObject()["reference"].isObject() ||
      !report["pins"].toObject()["compare"].isObject() || !report["macro"].isString())
    throw Error("Inconsistent comparison report " + path);
  bool sameReport = absolute(path) == reportPath_;
  int previousTab = views_->currentIndex();
  auto reference = report["reference_file"].toString();
  if (!liberty && reference != path_ && QFileInfo(reference).isFile() && !reference.endsWith(".gz"))
    load(reference);
  if (reference != path_) {
    path_.clear();
    original_.clear();
    hash_.clear();
    selected_.clear();
    conflict_ = false;
    sourceDeferred_ = false;
    macros_ = {};
    {
      QSignalBlocker blocker(source_);
      source_->clear();
    }
    source_->setReadOnly(true);
    setWindowFilePath({});
  }
  reportPath_ = absolute(path);
  reportHash_ = digest(bytes);
  report_ = report;
  comparison_->setReport(report);
  refreshViews();
  macro_->setCurrentText(report["macro"].toString());
  views_->setCurrentIndex(sameReport && views_->isTabEnabled(previousTab) ? previousTab : 2);
  statusBar()->showMessage(report["findings"].toArray().isEmpty()
                               ? "Comparison complete."
                               : "Select a finding to inspect the reference and candidate values.");
}
void Window::compareFiles() {
  runWorkflow(this, true, path_, [this](QStringList args) { execute(args); });
}
void Window::generateFiles() {
  runWorkflow(this, false, {}, [this](QStringList args) { execute(args); });
}
void Window::openExample() {
  if (dirty())
    throw Error("Save or reload the edited LEF before opening the sample.");
  if (!sampleFiles_.isValid())
    throw Error("Cannot create a folder for the sample comparison.");
  for (QString file : {"reference.lef", "candidate.lef"})
    writeBytes(sampleFiles_.filePath(file), readBytes(":/example/" + file));
  execute({"compare", "lef", sampleFiles_.filePath("reference.lef"),
           sampleFiles_.filePath("candidate.lef"), "--out-dir", sampleFiles_.path()});
}
void Window::filterPins() {
  int total = pins_->topLevelItemCount(), visible = 0;
  auto query = pinFilter_->text().trimmed();
  for (int i = 0; i < total; ++i) {
    auto item = pins_->topLevelItem(i);
    bool match = item->text(0).contains(query, Qt::CaseInsensitive);
    item->setHidden(!match);
    visible += match;
  }
  pinCount_->setText(query.isEmpty() ? QString("%1 %2").arg(total).arg(total == 1 ? "pin" : "pins")
                                     : QString("%1 of %2 pins").arg(visible).arg(total));
  if (auto item = pins_->currentItem(); item && item->isHidden()) {
    pins_->setCurrentItem(nullptr);
    select({});
  }
}
void Window::updateWorkspace() {
  const bool report = !report_.isEmpty();
  const bool physical = report_.value("schema") == "ghostcell-lef-compare-v1";
  const bool loaded = !path_.isEmpty();
  const bool editable = loaded && !report;
  designTools_->setVisible(loaded || report);
  pages_->setCurrentIndex(loaded || report ? 1 : 0);
  views_->setTabEnabled(0, loaded || physical);
  views_->setTabEnabled(1, loaded);
  views_->setTabEnabled(2, report);
  pinDock_->setVisible((loaded || physical) && views_->currentWidget() != comparison_);
  propertiesAction_->setVisible(editable);
  saveAction_->setEnabled(editable);
  exitComparison_->setVisible(report);
  pinControls_->setVisible(editable);
  editPin_->setEnabled(!selected_.isEmpty());
  deletePin_->setEnabled(!selected_.isEmpty());
  zoomAction_->setEnabled(!selected_.isEmpty());
  source_->setReadOnly(!editable);
  if (report) {
    QStringList files;
    for (QString key : {"reference_file", "compare_file"})
      files << report_.value(key).toString();
    auto ref = QFileInfo(files[0]).fileName(), candidate = QFileInfo(files[1]).fileName();
    if (ref == candidate && files[0] != files[1]) {
      ref = files[0];
      candidate = files[1];
    }
    document_->setText("Reference  " + ref + "     →     Candidate  " + candidate +
                       "     ·     Read-only");
    if (sampleFiles_.isValid() && QFileInfo(reportPath_).absolutePath() == sampleFiles_.path())
      document_->setText("Sample comparison   ·   " + document_->text());
    document_->setToolTip(files.join("\n"));
  } else {
    auto state = conflict_ ? "Changed on disk" : dirty() ? "Unsaved changes" : "Saved";
    document_->setText(QFileInfo(path_).fileName() + "     ·     " + state);
    if (loaded && sampleFiles_.isValid() && QFileInfo(path_).absolutePath() == sampleFiles_.path())
      document_->setText(document_->text() +
                         "   ·   Session copy. Use Save as to keep your edits.");
    document_->setToolTip(path_);
  }
}
void Window::editPin(bool add) {
  QString text = editorText(), name = macro_->currentText();
  auto macro = blockSpan(text, "MACRO", name);
  if (macro.start < 0)
    throw Error("Open an editable macro LEF first");
  auto pin = blockSpan(text.mid(macro.start, macro.length), "PIN", selected_);
  QString initial;
  if (!add && pin.start < 0)
    throw Error("Select a pin to edit");
  if (add)
    initial = "  PIN NEW_PIN\n    DIRECTION INPUT ;\n    USE SIGNAL ;\n    PORT\n      LAYER met1 "
              ";\n      RECT 0 0 1 1 ;\n    END\n  END NEW_PIN";
  else
    initial = text.mid(macro.start + pin.start, pin.length);
  auto result = propertyDialog(this, initial, true);
  if (!result)
    return;
  const QString edited = *result;
  auto renamed = edited.section('\n', 0, 0).simplified().section(' ', 1);
  if ((add || renamed != selected_) &&
      blockSpan(text.mid(macro.start, macro.length), "PIN", renamed).start >= 0)
    throw Error("Duplicate pin " + renamed);
  if (add) {
    int insert = text.indexOf('\n', macro.start) + 1;
    text.insert(insert, edited + "\n");
  } else
    text.replace(macro.start + pin.start, pin.length, edited);
  applySource(text);
}
void Window::deletePin() {
  auto text = editorText();
  auto macro = blockSpan(text, "MACRO", macro_->currentText());
  if (macro.start < 0)
    throw Error("Open an editable macro LEF first");
  auto p = blockSpan(text.mid(macro.start, macro.length), "PIN", selected_);
  if (p.start < 0)
    throw Error("Select a pin");
  if (QMessageBox::question(this, "Delete pin", "Delete " + selected_ + "?") != QMessageBox::Yes)
    return;
  text.remove(macro.start + p.start, p.length);
  applySource(text);
}
Result Window::execute(QStringList args) {
  if (args.value(0) == "ui") {
    auto op = args.value(1);
    if (op == "example" && args.size() == 2)
      openExample();
    else if (op == "open" && args.size() == 3)
      load(args[2]);
    else if (op == "tab" && args.size() == 3) {
      QStringList names{"layout", "source", "comparison"};
      auto index = names.indexOf(args[2]);
      if (index < 0)
        throw Error("Usage: ui tab layout|source|comparison");
      if (!views_->isTabEnabled(index))
        throw Error("Open a compatible file or report to use the " + args[2] + " tab");
      views_->setCurrentIndex(index);
    } else if (op == "select" && args.size() == 3) {
      select(args[2]);
      views_->setCurrentIndex(0);
      zoomPin();
    } else if (op == "set-pin" && args.size() == 5) {
      if (!report_.isEmpty())
        throw Error("Comparison reference is read-only.");
      auto text = editorText();
      auto macro = blockSpan(text, "MACRO", macro_->currentText());
      auto pin = blockSpan(text.mid(macro.start, macro.length), "PIN", args[2]);
      if (macro.start < 0 || pin.start < 0)
        throw Error("Unknown editable pin " + args[2]);
      int pos = macro.start + pin.start;
      text.replace(pos, pin.length, setPinProperty(text.mid(pos, pin.length), args[3], args[4]));
      applySource(text);
      select(args[2]);
    } else if (op == "reload" && (args.size() == 2 || args.mid(2) == QStringList{"--discard"})) {
      if (path_.isEmpty())
        throw Error("Open a LEF first");
      if (dirty() && args.size() == 2)
        throw Error("Use ui reload --discard to discard edits");
      auto old = dirty();
      source_->document()->setModified(false);
      try {
        load(path_);
      } catch (...) {
        source_->document()->setModified(old);
        throw;
      }
    } else if (op == "screenshot" && args.size() == 3) {
      if (!grab().save(args[2]))
        throw Error("Cannot write window image " + args[2]);
    } else if (op == "source" && args.size() == 3) {
      auto filename = QFile::encodeName(absolute(args[2]));
      auto code = Tcl_EvalFile(interp_, filename);
      auto output = QString::fromUtf8(Tcl_GetStringResult(interp_));
      log(output);
      return {output + "\n", {}, code == TCL_OK ? 0 : 1};
    } else if (op == "save" && args.size() == 2)
      save(false);
    else if (op == "raise") {
      raise();
      activateWindow();
    } else if (op == "close") {
      if (dirty())
        throw Error("Save or discard edits before closing");
      QTimer::singleShot(0, this, &QWidget::close);
    } else if (op != "status")
      throw Error("Usage: ui example | open FILE | tab layout|source|comparison | select PIN | "
                  "set-pin PIN FIELD VALUE | source FILE | reload [--discard] | save | "
                  "status | raise | close");
    return {json(Object{
        {"path", path_},
        {"tab", pages_->currentIndex() == 0
                    ? QString("start")
                    : QStringList{"layout", "source", "comparison"}.value(views_->currentIndex())},
        {"sha256", hash_},
        {"macro", macro_->currentText()},
        {"selected_pin", selected_},
        {"dirty", dirty()},
        {"conflict", conflict_},
        {"report", reportPath_},
        {"findings", report_.value("findings").toArray().size()}})};
  }
  auto r = dispatch(args);
  log(r.output);
  if (!r.document.isEmpty()) {
    if (r.document == path_ && dirty())
      refreshFiles();
    else if (dirty()) {
      auto message = "Saved output to " + r.document + ". The current LEF has unsaved edits.";
      log(message);
      statusBar()->showMessage(message);
    } else
      load(r.document);
  }
  return r;
}
void Window::closeEvent(QCloseEvent *event) {
  if (dirty() && QMessageBox::question(this, "Unsaved LEF", "Discard unsaved edits and close?") !=
                     QMessageBox::Yes) {
    event->ignore();
    return;
  }
  event->accept();
}
} // namespace gc
