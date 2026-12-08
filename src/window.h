#pragma once
#include "engine.h"
#include <QColor>
#include <QFileSystemWatcher>
#include <QMainWindow>
#include <QTimer>
#include <QTemporaryDir>
#include <QSet>
class QAbstractGraphicsShapeItem;
class QMenu;
class QStackedWidget;
class QPushButton;
class QLabel;
class QGraphicsView;
class QGraphicsScene;
class QPlainTextEdit;
class QLineEdit;
class QTreeWidget;
class QTreeWidgetItem;
class QComboBox;
class QTabWidget;
class Tcl_Interp;
class QCloseEvent;
namespace gc {
class ComparisonView;
class Window final : public QMainWindow {
public:
  explicit Window(QString session);
  ~Window() override;
  Result execute(QStringList args);
  void attachTerminal();
  Result evaluate(const QByteArray &script);
  void load(QString path);
  void closeEvent(QCloseEvent *event) override;

private:
  QString path_, hash_, original_, reportPath_, reportHash_, selected_;
  Object macros_, report_;
  bool overlapVisible_ = true, conflict_ = false, crlf_ = false;
  QGraphicsView *canvas_;
  QGraphicsScene *scene_;
  QPlainTextEdit *source_, *output_;
  QTreeWidget *pins_;
  ComparisonView *comparison_;
  QMap<QString, QList<QAbstractGraphicsShapeItem *>> pinShapes_;
  QMenu *layersMenu_;
  QSet<QString> hiddenLayers_;
  QLabel *overlayLegend_;
  QAction *obsAction_, *saveAction_, *propertiesAction_;
  QWidget *pinControls_;
  QDockWidget *pinDock_;
  QToolBar *designTools_;
  QStackedWidget *pages_;
  QLabel *document_, *pinCount_;
  QLineEdit *pinFilter_;
  QPushButton *editPin_, *deletePin_;
  QAction *zoomAction_;
  QTemporaryDir sampleFiles_;
  void updateWorkspace();
  void filterPins();
  void openExample();
  bool sourceDeferred_ = false, obsParsed_ = true;
  void populateSource();
  QString editorText() const;
  void refreshViews();
  void zoomPin();
  QLineEdit *command_;
  QComboBox *macro_;
  QTabWidget *views_;
  QAction *overlapAction_, *exitComparison_;
  bool eventFilter(QObject *watched, QEvent *event) override;
  QFileSystemWatcher watcher_;
  QTimer refresh_, preview_;
  void watchDocuments();
  Tcl_Interp *interp_;
  void buildUi();
  void updatePreview();
  void draw();
  void refreshFiles();
  void save(bool saveAs);
  void showReport(QString path);
  void clearReport();
  void compareFiles();
  void generateFiles();
  void log(QString message);

public:
  void reportError(const QString &message);

private:
  void invoke(std::function<void()> action);
  void select(QString name);
  void editPin(bool add);
  void deletePin();
  void applySource(QString text);
  QString currentText() const;
  bool dirty() const;
  void requireClean(QString target);
};
} // namespace gc
