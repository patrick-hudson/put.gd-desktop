// A small window for tests against a real compositor: each line on standard input
// becomes its title, "close" hides it, and "shown" says that it was drawn. With "pointerless"
// and a screen's name as its arguments it fills that screen and hides the mouse pointer, as a video player does.
#include <QGuiApplication>
#include <QPainter>
#include <QRasterWindow>
#include <QScreen>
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
 QGuiApplication app(argc,argv);TitleWindow window;window.setTitle("first");window.resize(200,120);
 if(const auto arguments=app.arguments();arguments.value(1)=="pointerless"){
  for(auto* screen:app.screens())if(screen->name()==arguments.value(2)){window.setScreen(screen);window.setGeometry(screen->geometry());}
  window.setCursor(Qt::BlankCursor);window.showFullScreen();
 }else window.show();
 QSocketNotifier input(0,QSocketNotifier::Read);
 QObject::connect(&input,&QSocketNotifier::activated,&app,[&]{
  std::string line;if(!std::getline(std::cin,line)||line=="close"){input.setEnabled(false);window.hide();app.quit();return;}
  window.setTitle(QString::fromStdString(line));
 });
 return app.exec();
}
