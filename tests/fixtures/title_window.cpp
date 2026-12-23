// A small window for tests against a real compositor: each line on standard input
// becomes its title, "close" hides it, and "shown" says that it was drawn.
#include <QGuiApplication>
#include <QPainter>
#include <QRasterWindow>
#include <QSocketNotifier>
#include <cstdio>
#include <iostream>
#include <string>
#include <utility>
namespace {
class TitleWindow:public QRasterWindow {
 bool told_=false;
 void paintEvent(QPaintEvent*) override{QPainter(this).fillRect(QRect(QPoint(),size()),Qt::darkCyan);if(!std::exchange(told_,true)){std::puts("shown");std::fflush(stdout);}}
};
}
int main(int argc,char** argv){
 QGuiApplication app(argc,argv);TitleWindow window;window.setTitle("first");window.resize(200,120);window.show();
 QSocketNotifier input(0,QSocketNotifier::Read);
 QObject::connect(&input,&QSocketNotifier::activated,&app,[&]{
  std::string line;if(!std::getline(std::cin,line)||line=="close"){input.setEnabled(false);window.hide();app.quit();return;}
  window.setTitle(QString::fromStdString(line));
 });
 return app.exec();
}
