#include "SettingsGuiFixture.h"
#include <algorithm>
class SettingsGui:public SettingsGuiFixture {
 Q_OBJECT
private slots:
 // Opening Settings on an existing configuration (mixed providers, an action
 // routed to a non-default destination) rewrites nothing: routes stay as saved.
 void openingExistingConfigurationPreservesExactFileAndRoutes(){
  QTemporaryDir dir;
  SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto profiles=doc["profiles"].toArray();
  auto proton=profiles[1].toObject();proton["provider"]="proton-drive";proton["settings"]=ProtonProvider::defaults();profiles[1]=proton;
  auto backblaze=profiles[2].toObject();backblaze["provider"]="backblaze-b2";auto settings=b2::defaults();settings["bucket"]="synthetic-bucket";backblaze["settings"]=settings;profiles[2]=backblaze;
  doc["profiles"]=profiles;
  QVERIFY(service.save(doc,{}));
  QFile file(service.path());QVERIFY(file.open(QIODevice::ReadOnly));const auto bytes=file.readAll();file.close();
  const auto revision=service.revision();
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  int writes=0;
  fixture.client.beforeDispatch=[&](const QString& method,const QJsonObject&){if(method=="settings.save"||method=="settings.patch")++writes;};
  MainWindow window(fixture.session);window.navigate("destinations");window.show();
  QCOMPARE(window.findChild<QListWidget*>("destinationList")->count(),doc["profiles"].toArray().size());
  const auto state=window.settings()->saveViewState();QVERIFY(!state.contains("stateError"));
  MainWindow reopened(fixture.session);QVERIFY(reopened.settings()->restoreViewState(state));
  fixture.session.invalidate();PUTGD_COMPARE_STEADY(writes,0,650);
  QCOMPARE(writes,0);QCOMPARE(service.document(),doc);QCOMPARE(service.revision(),revision);
  QVERIFY(file.open(QIODevice::ReadOnly));QCOMPARE(file.readAll(),bytes);
 }
 // A configuration written before scroll capture has neither of its preferences. Settings shows
 // their defaults without adding them, so after a saved edit nothing reads as unsaved and an
 // explicit action still runs (f44, nightly 26.1120.5780: Upload clipboard was refused).
 void untouchedScrollCaptureKeysLeaveNothingUnsaved(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=threeDestinations();auto preferences=doc["preferences"].toObject();preferences.remove("scrollCaptureMaxHeight");preferences.remove("scrollCaptureFromTop");doc["preferences"]=preferences;
  QVERIFY(service.save(doc,{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();
  auto* notifications=window.settings()->findChild<QCheckBox*>("notifications");QVERIFY(notifications);
  const bool shown=notifications->isChecked();notifications->click();
  PUTGD_TRY_COMPARE(service.document()["preferences"].toObject()["notifications"].toBool(),!shown);
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&!window.settings()->actionSaveError());
  const auto saved=service.document()["preferences"].toObject();
  QVERIFY(!saved.contains("scrollCaptureMaxHeight")&&!saved.contains("scrollCaptureFromTop"));
  // Updates is optional too: turning off the daily check saves it without leaving Settings unsaved.
  QVERIFY(!saved.contains("updates"));
  auto* check=window.settings()->findChild<QCheckBox*>("checkForUpdates");QVERIFY(check&&check->isChecked());check->click();
  PUTGD_TRY_VERIFY(service.document()["preferences"].toObject()["updates"].toObject()["check"]==QJsonValue(false));
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&!window.settings()->actionSaveError());
  // Turning it back on, and a maximum height changed and changed back, leave nothing unsaved either.
  check->click();PUTGD_TRY_VERIFY(!service.document()["preferences"].toObject()["updates"].toObject().contains("check")||service.document()["preferences"].toObject()["updates"].toObject()["check"]==QJsonValue(true));
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&!window.settings()->actionSaveError());
  // The anonymous version count has its own switch, on by default, saved as updates.versionCount.
  auto* count=window.settings()->findChild<QCheckBox*>("sendVersionCount");QVERIFY(count&&count->isChecked());count->click();
  PUTGD_TRY_VERIFY(service.document()["preferences"].toObject()["updates"].toObject()["versionCount"]==QJsonValue(false));
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&!window.settings()->actionSaveError());
  auto* height=window.settings()->findChild<QSpinBox*>("scrollCaptureMaxHeight");QVERIFY(height);
  height->setValue(40000);PUTGD_TRY_COMPARE(service.document()["preferences"].toObject()["scrollCaptureMaxHeight"].toInt(),40000);
  height->setValue(30000);PUTGD_TRY_COMPARE(service.document()["preferences"].toObject()["scrollCaptureMaxHeight"].toInt(30000),30000);
  PUTGD_TRY_VERIFY(window.settings()->flushAutosave()&&!window.settings()->actionSaveError());
 }
 // The status band ends in the same state whether the window opened at a width
 // or was resized to it, either way, and gives way in order: the delay control
 // stays whole, "Settings save automatically" goes before the version, then
 // the output summary shortens (W7 of #1532: with the delay control, a long
 // destination and a full-length version, 1,060 px dropped the version and
 // showed the explanation).
 void statusBandFitsALiveResizeAsAFreshLayout(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});
  auto doc=Settings::developmentTemplate();auto profiles=doc["profiles"].toArray();auto profile=profiles.first().toObject();profile["label"]="Tray acceptance HTTP destination with a long label";profiles[0]=profile;doc["profiles"]=profiles;
  doc["captureDefaults"]=QJsonObject{{"destination","upload"},{"profileId",profile["id"]},{"publicationMode","default"}};
  auto archive=doc["archive"].toObject();archive["keepUploads"]=true;doc["archive"]=archive;auto preferences=doc["preferences"].toObject();preferences["captureDelaySeconds"]=5;doc["preferences"]=preferences;
  QVERIFY(service.save(doc,{}));CredentialStore secrets;UiSessionFixture fixture(service,secrets);
  // A development build's version as it reads on a real desktop, wider than "Settings save automatically".
  const auto longVersion=[&]{fixture.session.applySnapshot({{"settings",QJsonObject{{"document",fixture.session.document()},{"metadata",fixture.session.metadata()}}},{"diagnostics",fixture.session.diagnostics()},{"build",QJsonObject{{"version","26.1114.5029-dev+gb91a65c2ee63"},{"dirty",false}}},{"residentEpoch",fixture.session.residentEpoch()},{"operationsReady",true}});};
  const auto band=[](MainWindow& window){
   auto* summary=window.findChild<QToolButton*>("captureOutputSummary");auto* delay=window.findChild<QToolButton*>("captureDelayControl");
   const bool explanation=window.findChild<QLabel*>("autosaveExplanation")->isVisibleTo(&window),version=window.findChild<QLabel*>("appVersion")->isVisibleTo(&window)||window.findChild<QWidget*>("appVersionGroup")->isVisibleTo(&window);
   return QStringList{QString("window %1").arg(window.width()),QString("summary %1").arg(summary->isVisibleTo(&window)?summary->width():0),QString("delay whole %1").arg(delay->width()>=delay->sizeHint().width()),QString("explanation %1").arg(explanation),QString("version %1").arg(version)};
  };
  const auto ordered=[](const QStringList& state){return !state.contains("explanation 1")||state.contains("version 1");};
  for(const auto* page:{"settings","destinations"}){
   const auto open=[&](MainWindow& window,int width){window.navigate(page);window.resize(width,880);window.show();longVersion();PUTGD_TRY_VERIFY(window.findChild<QLabel*>("appVersion")->text().startsWith("26.1114"));};
   MainWindow resized(fixture.session);open(resized,1440);
   for(const int width:{1440,1320,1200,1100,1060,1200,1440}){
    resized.resize(width,880);longVersion();
    MainWindow fresh(fixture.session);open(fresh,width);
    PUTGD_TRY_COMPARE(band(resized),band(fresh));
    const auto state=band(fresh);QVERIFY2(ordered(state),qPrintable(page+state.join(", ")));QVERIFY2(!state.contains("summary 0")&&state.contains("delay whole 1"),qPrintable(page+state.join(", ")));
   }
  }
 }
 // Pages are found by their stable key, never by tab or rail text: with every page's tab and
 // rail text changed, showPage, currentPage and ui.settingsPage still find each page by the
 // same key agents send today, so rewording a page can't lose it.
 void pagesAreFoundByKeyNotText(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();auto* settings=window.settings();
  auto* tabs=settings->findChild<QTabWidget*>("settingsTabs");auto* rail=settings->findChild<QListWidget*>("settingsNavigation");QVERIFY(tabs&&rail);
  QCOMPARE(tabs->count(),SettingsWindow::pageKeys().size());
  for(int i=0;i<tabs->count();++i){tabs->setTabText(i,QStringLiteral("Renamed %1").arg(i));rail->item(i)->setText(QStringLiteral("Renamed %1").arg(i));}
  for(const auto& key:SettingsWindow::pageKeys()){
   QVERIFY2(!SettingsWindow::pageName(key).isEmpty(),qPrintable(key));
   QVERIFY2(settings->showPage(key),qPrintable(key));QCOMPARE(settings->currentPage(),key);
   QCOMPARE(tabs->currentIndex(),SettingsWindow::pageKeys().indexOf(key));
   QJsonObject answer;Error failed;settings->settingsPageCommand({{"action","show"},{"page",key}},[&](Error e,QJsonObject r){failed=e;answer=r;});
   QVERIFY2(!failed,qPrintable(failed.message));QCOMPARE(answer["page"].toString(),key);QCOMPARE(answer["current"].toBool(),true);
  }
  QVERIFY(!settings->showPage("Save & share"));QVERIFY(!settings->showPage("Renamed 2"));
 }
 // Responsive layout (visual-language.md): Settings content follows the window up to one readable
 // column, or two where both fit; a caption never wraps while its row has room; nothing clips or
 // scrolls sideways at the minimum window; in two columns the sections, Tab order and agents read
 // down the left column, then the right. CTest also runs this at 1.5x text.
 void responsiveLayoutFollowsTheWindow(){
  QTemporaryDir dir;SettingsService service(dir.filePath("config.json"),[](auto,auto){return Error{};});QVERIFY(service.save(threeDestinations(),{}));
  CredentialStore secrets;UiSessionFixture fixture(service,secrets);MainWindow window(fixture.session);window.navigate("settings");window.show();auto* settings=window.settings();
  const auto inspect=[&](const QString& page){QJsonObject answer;settings->settingsPageCommand({{"action","inspect"},{"page",page}},[&](Error,QJsonObject r){answer=r;});return answer;};
  const QStringList pages{"General","Capture","Output","Text","Shortcuts","Advanced"};
  for(const auto& size:{QSize(1060,680),QSize(1440,880),QSize(1920,1080),QSize(2560,1440)}){
   window.resize(size.expandedTo(window.minimumSize()));
   for(const auto& page:pages){
    QVERIFY(settings->showPage(page));auto* scroll=qobject_cast<QScrollArea*>(settings->findChild<QTabWidget*>("settingsTabs")->currentWidget());QVERIFY(scroll);
    QWidget* column=nullptr;for(auto* widget:scroll->widget()->findChildren<QWidget*>())if(widget->objectName().endsWith("PreferenceColumn"))column=widget;QVERIFY(column);
    const int room=scroll->viewport()->width()-2*Ui::space(Ui::Space::xxl);
    const auto rule=page=="Shortcuts"?Ui::keyRows:Ui::ColumnRule{};PUTGD_TRY_COMPARE(column->width(),Ui::contentWidth(room,true,rule));
    const auto answer=inspect(page);const int columns=answer["columns"].toInt();
    QCOMPARE(columns,Ui::splitsInto2(room,page=="Shortcuts"?Ui::keyRows:Ui::ColumnRule{})?2:1);QCOMPARE(answer["contentWidth"].toInt(),column->width());
    QVERIFY2(column->width()<=(columns==2?2*Ui::scaled(rule.maximum)+Ui::columnGap():Ui::scaled(rule.single)),qPrintable(page));
    // As wide as the rule allows wherever the window has the room (the old layout stayed at 760).
    if(room>=Ui::scaled(rule.single))QVERIFY(column->width()>=Ui::scaled(rule.single));
    // Choices and captions are sized on a later event loop pass, so these must still hold once it ran:
    const auto pageProblem=[&]()->QString{
    for(auto* widget:scroll->widget()->findChildren<QWidget*>()){
     if(!widget->isVisibleTo(scroll)||widget->isWindow())continue;
     // Nothing reaches past the page: no clipping and no sideways scrolling.
     const int right=widget->mapTo(scroll->widget(),QPoint(widget->width(),0)).x();
     if(!(right<=scroll->viewport()->width()))return QString("%1 %2x%3: %4 ends at %5 of %6").arg(page).arg(size.width()).arg(size.height()).arg(widget->objectName()+":"+widget->metaObject()->className()).arg(right).arg(scroll->viewport()->width());
     // Nothing reaches past its own section: a two-column page never overflows a column.
     for(QWidget* section=widget->parentWidget();section&&section!=scroll->widget();section=section->parentWidget())if(section->property("preferenceSection").toBool()||section->property("preferenceCard").toBool()){const int end=widget->mapTo(section,QPoint(widget->width(),0)).x();if(end>section->width())return QString("%1 %2: %3 ends at %4 of its section's %5").arg(page).arg(size.width()).arg(widget->objectName()+":"+widget->metaObject()->className()).arg(end).arg(section->width());break;}
     // A dropdown starts at its value's left edge, beside the label column.
     if(auto* combo=qobject_cast<QComboBox*>(widget);combo&&combo->property("preferenceChoice").isValid())for(QWidget* value=combo->parentWidget();value&&value!=scroll->widget();value=value->parentWidget())if(value->objectName().endsWith("PreferenceValue")){if(const int x=combo->mapTo(value,QPoint()).x();x!=0)return QString("%1 %2: %3 starts %4 px into its value").arg(page).arg(size.width()).arg(combo->objectName()).arg(x);break;}
     // A dropdown shows its whole current choice.
     if(auto* combo=qobject_cast<QComboBox*>(widget);combo&&!combo->isEditable()&&combo->property("preferenceChoice").isValid()){const int need=combo->fontMetrics().horizontalAdvance(combo->currentText())+Ui::scaled(Ui::Metric::splitZone);if(combo->width()<need)return QString("%1 %2: %3 is %4 px for \"%5\" (%6)").arg(page).arg(size.width()).arg(combo->objectName()).arg(combo->width()).arg(combo->currentText()).arg(need);}
     // A caption wraps only when its row is narrower than its one line.
     if(auto* label=qobject_cast<QLabel*>(widget);label&&label->property("uiFitCaption").toBool()){
      const int line=label->fontMetrics().horizontalAdvance(QString(label->text()).replace("&&","&"));int help=0;for(auto* button:label->parentWidget()->findChildren<QToolButton*>(Qt::FindDirectChildrenOnly))help+=button->width()+Ui::space(Ui::Space::xs);
      if(label->parentWidget()->width()>=line+help+Ui::space(Ui::Space::xs))if(!(label->heightForWidth(label->width())==label->heightForWidth(QWIDGETSIZE_MAX)))return QString("%1 %2: \"%3\" wraps at %4 of %5").arg(page).arg(size.width()).arg(label->text()).arg(label->width()).arg(line);}
    }
    // Every caption starts at its card's inner edge (the rows' 16 px inset), however wide its value is.
    {int edge=-1;for(auto* label:scroll->widget()->findChildren<QLabel*>())if(label->property("uiFitCaption").toBool()&&label->isVisibleTo(scroll)){QWidget* card=label;while(card&&!card->property("preferenceCard").toBool())card=card->parentWidget();if(!card)continue;const int x=label->mapTo(card,QPoint()).x();if(edge<0)edge=Ui::space(Ui::Space::l);if(!(edge==x))return QString("%1 %2: \"%3\" starts at %4 in its card, other captions at %5").arg(page).arg(size.width()).arg(label->text()).arg(x).arg(edge);}}
     return {};};
    {const auto settled=[&]{const auto problem=pageProblem();if(!problem.isEmpty())qWarning("%s",qPrintable(problem));return problem.isEmpty();};PUTGD_VERIFY_STEADY(settled(),120);}
    // In two columns, the sections, keyboard order and the agent answer read left column first.
    if(columns==2){
     QWidget* owner=nullptr;for(auto* widget:scroll->widget()->findChildren<QWidget*>())if(page=="Shortcuts"?widget->objectName()=="shortcutGroups":widget->objectName().endsWith("PreferenceSections"))owner=widget;
     QVERIFY(owner);auto* flow=dynamic_cast<Ui::CardColumns*>(owner->layout());QVERIFY(flow);
     QList<QWidget*> shown;for(int i=0;i<flow->count();++i)if(auto* w=flow->itemAt(i)->widget();w&&w->isVisibleTo(scroll))shown<<w;
     int last=0;bool right=false;for(auto* w:shown){const int c=flow->columnOf(flow->itemAt(flow->indexOf(w)));QVERIFY(c>=last);last=c;right|=c==1;if(c==0)QCOMPARE(w->x(),0);else QVERIFY(w->x()>=owner->width()/2);}
     QVERIFY2(right,qPrintable(page));
     // Tab order: the focusable controls of each section come in section order.
     QList<int> order;QWidget* start=shown.first();QWidget* step=start;for(int guard=0;guard<2000;++guard){step=step->nextInFocusChain();if(step==start)break;if(!step->isVisibleTo(scroll)||!(step->focusPolicy()&Qt::TabFocus)||!step->isEnabled())continue;for(int i=0;i<shown.size();++i)if(shown[i]->isAncestorOf(step)){if(order.isEmpty()||order.last()!=i)order<<i;break;}}
     QVERIFY2(std::is_sorted(order.cbegin(),order.cend()),qPrintable(page));
    }
   }
  }
  // #2258: the destination's name stays whole in its header at every size; when the name, its state
  // and the actions don't fit one row, the actions go under the name.
  // Both the default destination and another one, whose header also shows Make default….
  for(const int row:{0,1})for(const auto& size:{QSize(1060,680),QSize(1440,880),QSize(1920,1080)}){
   window.resize(size.expandedTo(window.minimumSize()));window.navigate("destinations");auto* list=window.findChild<QListWidget*>("destinationList");QVERIFY(list&&list->count()>row);list->setCurrentRow(row);
   auto* name=window.findChild<QLineEdit*>("destinationLabel");auto* header=window.findChild<QWidget*>("destinationHeader");auto* actions=window.findChild<QWidget*>("destinationActions");auto* makeDefault=window.findChild<QWidget*>("makeDefaultDestination");auto* state=window.findChild<QLabel*>("destinationProviderState");QVERIFY(name&&header&&actions&&makeDefault&&state);
   const auto inHeader=[&](QWidget* w){return w->isHidden()||header->rect().contains(QRect(w->mapTo(header,QPoint()),w->size()));};
   auto* grid=qobject_cast<QGridLayout*>(header->layout());QVERIFY(grid);
   const auto boxOf=[&](QWidget* w)->QLayout*{for(int i=0;i<grid->count();++i)if(auto* box=grid->itemAt(i)->layout();box&&box->indexOf(w)>=0)return box;return nullptr;};
   const auto problem=[&]()->QString{
    const auto where=QString("row %1 at %2: ").arg(row).arg(size.width());
    if(!name->isVisible()||name->width()<name->sizeHint().width())return where+QString("the name is %1 px of %2").arg(name->width()).arg(name->sizeHint().width());
    if(!inHeader(actions)||!inHeader(makeDefault)||!inHeader(state))return where+"an action or the state reaches past the header";
    if(!state->isHidden()&&state->width()<state->sizeHint().width())return where+QString("the state is %1 px of %2").arg(state->width()).arg(state->sizeHint().width());
    // The arrangement is the one this width calls for. The header re-fits on a later pass, so straight
    // after a resize it still shows the previous width's arrangement, whole but stale (#2266).
    auto* title=boxOf(name);auto* buttons=boxOf(makeDefault);if(!title||!buttons)return where+"the name's or the actions' row is not in the header";
    const bool wrap=title->sizeHint().width()+grid->horizontalSpacing()+buttons->sizeHint().width()>header->width();
    if(header->property("actionsWrapped").toBool()!=wrap)return where+QString("the actions are %1 in a %2 px header").arg(wrap?"beside the name":"under the name").arg(header->width());
    // Wrapped, the actions start under the name; on one row they sit beside it. Measured from the name, not
    // the header's top: while the page settles the header can be taller for a pass, with its rows lower.
    const auto first=makeDefault->isHidden()?actions:makeDefault;const int top=first->mapTo(header,QPoint()).y(),nameTop=name->mapTo(header,QPoint()).y(),nameBottom=nameTop+name->height();
    if(wrap?first->mapTo(header,QPoint()).x()!=0||top<nameBottom:top>=nameBottom||top+first->height()<=nameTop)return where+QString("the actions start at %1,%2, the name at %3, not %4").arg(first->mapTo(header,QPoint()).x()).arg(top).arg(nameTop).arg(wrap?"under the name":"beside it");
    return {};};
   PUTGD_COMPARE_STEADY(problem(),QString(),150);
   // A wide window keeps one row.
   if(size.width()>=1920)QVERIFY(!header->property("actionsWrapped").toBool());
  }
  window.navigate("settings");
  // Opening a section's disclosure at a fixed width never moves a section to the other column, and
  // crossing the breakpoint and back keeps the focused control focused.
  {window.resize(1920,1080);QVERIFY(settings->showPage("Shortcuts"));auto* groups=settings->findChild<QWidget*>("shortcutGroups");auto* flow=dynamic_cast<Ui::CardColumns*>(groups->layout());QVERIFY(flow);
   const int room=qobject_cast<QScrollArea*>(settings->findChild<QTabWidget*>("settingsTabs")->currentWidget())->viewport()->width()-2*Ui::space(Ui::Space::xxl);
   PUTGD_TRY_COMPARE(flow->columns(),Ui::splitsInto2(room,Ui::keyRows)?2:1);
   const auto columnsNow=[&]{QList<int> out;for(int i=0;i<flow->count();++i)out<<flow->columnOf(flow->itemAt(i));return out;};const auto placed=columnsNow();
   QCOMPARE(placed,QList<int>({0,1,1,1}));
   window.activateWindow();PUTGD_TRY_VERIFY(window.isActiveWindow());auto* field=settings->findChild<QWidget*>("recordRegionShortcut");field->setFocus(Qt::TabFocusReason);PUTGD_TRY_VERIFY(field->hasFocus());
   window.resize(window.minimumSize());PUTGD_TRY_COMPARE(flow->columns(),1);window.resize(1920,1080);PUTGD_TRY_COMPARE(columnsNow(),placed);
   QVERIFY(field->hasFocus());}
  // Hotkeys keep all 17 rows across the four named Option A cards.
  const auto hotkeys=inspect("Shortcuts")["cards"].toArray();QCOMPARE(hotkeys.size(),4);
  QCOMPARE(hotkeys[0].toObject()["title"].toString(),QString("Screen capture"));
  QCOMPARE(hotkeys[0].toObject()["rows"].toArray().size(),10);
  QCOMPARE(hotkeys[1].toObject()["title"].toString(),QString("Copy to clipboard"));
  QCOMPARE(hotkeys[1].toObject()["rows"].toArray().size(),2);
  QCOMPARE(hotkeys[2].toObject()["title"].toString(),QString("Upload"));
  QCOMPARE(hotkeys[2].toObject()["rows"].toArray().size(),3);
  QCOMPARE(hotkeys[3].toObject()["title"].toString(),QString("Albums"));
  QCOMPARE(hotkeys[3].toObject()["rows"].toArray().size(),2);
  for(const auto& action:Settings::shortcutOrder())QVERIFY2(settings->findChild<QLineEdit*>("shortcut"+action.left(1).toUpper()+action.mid(1)),qPrintable(action));
 }

};
QTEST_MAIN(SettingsGui)
#include "test_settings_general.moc"
