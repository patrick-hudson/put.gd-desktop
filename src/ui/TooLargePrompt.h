#pragma once
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <QWidget>

class QLabel;class QPushButton;
class QStackedLayout;
namespace putgd::Ui {class ElidedLabel;}

// #2183: what the editor shows instead of itself when a scrolling capture is over
// its 24-megapixel admission. It says so and why (the capture's size against the
// limit), and offers the capture without editing: Upload (or keep the local copy,
// on a local-only route) at once with no further question, Save a copy… to a
// file, or Discard. Saving a copy leaves the panel open, as the editor's does.
// put.gd's own panel, drawn like the sensitive text prompt: no desktop title bar
// or frame, dragged by its body, Escape discards.
namespace putgd {
class FileDialog;
class TooLargePrompt final:public QWidget {
 Q_OBJECT
public:
 struct Model {
  int width=0,height=0;
  qint64 limitPixels=0;
  QString destination; // "Upload to S3 · Shared link", or the local archive's summary
  bool uploads=true;   // the route uploads; otherwise the first choice keeps the local copy
  bool canSubmit=true; // false when no output is enabled (Local only with archiving off)
  bool sensitiveCheck=false; // Check captures for sensitive text is on: the panel says this image can't be checked
 };
 explicit TooLargePrompt(Model,QWidget* parent=nullptr);
 // {phase: "too_large", width, height, megapixels, limitMegapixels, destination, uploadLabel,
 //  shown, choices (none while a copy saves), saving, saved?, saveError?, fileDialog}
 QJsonObject state() const;
 // upload or cancel; false once decided or for any other choice.
 bool choose(const QString& choice);
 bool decided() const {return decided_;}
 // Save a copy…: opens the chooser; false while one is open, a copy is saving, or after a decision.
 bool openSaveDialog();
 FileDialog& fileDialog() const {return *chooser_;}
 // The copy's outcome from whoever wrote it: the saved path, or why it failed.
 void showSaving();
 void showSaved(const QString& path);
 void showSaveFailed(const QString& reason);
 bool saving() const {return saving_;}
 // The words the person reads (tests and inspect).
 static QString summary(int width,int height,qint64 limitPixels,bool warnUnchecked);
 static QString hint(int width,qint64 limitPixels);
signals:
 void chosen(const QString& choice);
 void saveRequested(const QString& path);
protected:
 void closeEvent(QCloseEvent*) override;
 void keyPressEvent(QKeyEvent*) override;
 void paintEvent(QPaintEvent*) override;
 void mousePressEvent(QMouseEvent*) override;
 void showEvent(QShowEvent*) override;
private:
 void fit();
 void refresh();
 bool chooseCopy(const QString& suggested);
 void takeFocus();
 Model model_;bool decided_=false,saving_=false;int room_=0;
 QString saved_,saveError_;
 FileDialog* chooser_=nullptr;
 QPushButton *upload_=nullptr,*save_=nullptr,*cancel_=nullptr;
 QLabel* hint_=nullptr;Ui::ElidedLabel* line_=nullptr;QStackedLayout* status_=nullptr;
};
}
