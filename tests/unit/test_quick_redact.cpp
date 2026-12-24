// Quick redact (#1428, decision 5): one table over the matching function. A
// row is recognized words in reading order ("|" starts a new line), the
// categories asked for, and every match expected as "category: words".
#include "editor/QuickRedact.h"
#include "editor/FalseAlarmReport.h"
#include <QJsonArray>
#include <QJsonDocument>
#include "fixtures/Waits.h"
#include <QCryptographicHash>
#include <QPainter>
#include <QRegularExpression>
#include <QJsonObject>
#include <QTest>
#include <ctime>
#include <tuple>
using namespace putgd::editor;
namespace {
QList<RecognizedWord> words(const QString& page) {
 QList<RecognizedWord> out;int line=0,x=0;bool gap=false;
 for(const auto& token:QStringView(page).split(' ',Qt::SkipEmptyParts)){
  if(token==QLatin1String("|")){++line;x=0;continue;}
  if(token==QLatin1String("~~~~")){gap=true;continue;}
  // What follows a column gap ends at one right edge in every row.
  if(gap){gap=false;const auto rest=page.mid(token.begin()-page.begin()).section(QStringLiteral(" | "),0,0);x=800-int(rest.size())*8;}
  out.append({token.toString(),QRect(x,line*30,int(token.size())*8,20),90,line});x+=int(token.size())*8+8;
 }
 return out;
}
QStringList found(const QList<RecognizedWord>& candidates,const QStringList& categories) {
 QStringList out;
 for(const auto& match:quickRedact::find(candidates,categories)){QStringList text;for(const int w:match.words)text.append(candidates.at(w).text);out.append(match.category+": "+text.join(' '));}
 return out;
}
const QStringList all{"email","phone","ip","card","key"};
QStringList found(const QList<RecognizedWord>& candidates,const quickRedact::Result& result) {
 QStringList out;
 for(const auto& match:result.matches){QStringList text;for(const int w:match.words)text.append(candidates.at(w).text);out.append(match.category+": "+text.join(' '));}
 return out;
}
// #1940: hex and base64 that no scanner reads as a secret in source, made at run time from a seed.
QString hexOf(const char* seed,int length) {
 QByteArray out;for(int i=0;out.size()<length;++i)out+=QCryptographicHash::hash(QByteArray(seed)+QByteArray::number(i),QCryptographicHash::Sha256).toHex();
 return QString::fromLatin1(out.left(length));
}
QString base64Of(const char* seed,int length) {
 QByteArray out;for(int i=0;out.size()<length;++i)out+=QCryptographicHash::hash(QByteArray(seed)+QByteArray::number(i),QCryptographicHash::Sha256).toBase64(QByteArray::OmitTrailingEquals);
 return QString::fromLatin1(out.left(length));
}
quickRedact::Sources account(const QString& login,const QString& realName) {quickRedact::Sources s;s.login=login;s.realName=realName;return s;}
quickRedact::Sources terms(const QStringList& list) {quickRedact::Sources s;s.terms=list;return s;}
// The thread's CPU time for one run: unlike the clock on the wall, it leaves out the wait for a busy machine (#2112, #3244).
double cpuMs(const std::function<void()>& run) {
 timespec from{},to{};clock_gettime(CLOCK_THREAD_CPUTIME_ID,&from);
 run();
 clock_gettime(CLOCK_THREAD_CPUTIME_ID,&to);return double(to.tv_sec-from.tv_sec)*1e3+double(to.tv_nsec-from.tv_nsec)/1e6;
}
quickRedact::Sources patterns(const QStringList& list) {quickRedact::Sources s;s.patterns=list;return s;}
}
Q_DECLARE_METATYPE(putgd::editor::quickRedact::Sources)
class QuickRedactTest final:public QObject {
 Q_OBJECT
private slots:
 // #2134: each match names the rule that fired, for a false-alarm report: its kind and form, and for the
 // user's own list only "list.word" or the pattern's number, never the word or pattern.
 void eachMatchNamesItsRule() {
  const auto token="ghp_"+hexOf("rule2134",36);
  const auto page=words("mail jane@example.com | call +1 415 555 0100 | host 10.0.0.12 | card 4111 1111 1111 1111 | token "+token);
  QHash<QString,QString> rules;for(const auto& match:quickRedact::find(page,all))rules[match.category]=match.rule;
  QCOMPARE(rules.value("email"),QString("email"));QCOMPARE(rules.value("phone"),QString("phone"));QCOMPARE(rules.value("ip"),QString("ip.v4"));
  // #3667: a card's end and an address read as one word keep the address's own rule.
  const auto joined=quickRedact::find(words("51051051051051002001:db8::1f x"),{"ip"});
  QCOMPARE(joined.size(),1);QCOMPARE(joined.first().rule,QString("ip.v6"));
  QCOMPARE(rules.value("card"),QString("card"));QVERIFY2(rules.value("key").startsWith("key.prefix."),qPrintable(rules.value("key")));
  const auto listed=words("Project Aurora ticket JIRA-42");
  quickRedact::Sources sources;sources.terms={"Project Aurora"};sources.patterns={"\\bJIRA-\\d+\\b"};
  QStringList seen;for(const auto& match:quickRedact::find(listed,{"list"},sources,2000).matches)seen.append(match.rule);
  QCOMPARE(seen,(QStringList{"list.word","list.pattern.1"}));
  // A match is still its kind and words: the rule takes no part in comparing two.
  QCOMPARE((quickRedact::Match{"card",{1,2},"card"}),(quickRedact::Match{"card",{1,2}}));
 }
 // #2134: the helper's part of a false-alarm report: each finding's recognized text, words, lines, boxes, marks
 // and rule, every recognized word, how recognition read the page, and nothing of the user's saved patterns.
 // Past its size, only the lines around each match are listed.
 void aFalseAlarmReportListsEachFindingAndItsWords() {
  falseAlarm::Input input;
  input.run.candidates=words("Ticket JIRA-42 | call +1 415 555 0100 | Thanks");
  quickRedact::Sources sources;sources.patterns={"\\bJIRA-\\d+\\b"};
  input.run.matches=quickRedact::find(input.run.candidates,{"phone","list"},sources,2000).matches;QCOMPARE(input.run.matches.size(),2);
  for(const auto& match:std::as_const(input.run.matches)){QRect box;for(const int w:match.words)box|=input.run.candidates.at(w).rect;input.run.marks.append({box});}
  input.run.recognition={{"engine",QJsonObject{{"name","tesseract"},{"version","5.5.0"},{"scale",2.0}}}};input.run.valid=true;
  input.reportedFrom="prompt";input.image=QSize(800,100);input.findings={{"found",QJsonObject{{"phone",1}}},{"complete",true}};
  input.covered={{"list",1}};input.categories={"phone","list"};input.cover={"list"};
  const auto report=falseAlarm::build(input);
  QCOMPARE(report["reportedFrom"].toString(),QString("prompt"));QCOMPARE(report["recognition"].toObject()["engine"].toObject()["scale"].toDouble(),2.0);
  const auto findings=report["findings"].toArray();QCOMPARE(findings.size(),2);
  QHash<QString,QJsonObject> byKind;for(const auto& value:findings)byKind.insert(value.toObject()["kind"].toString(),value.toObject());
  QCOMPARE(byKind["phone"]["text"].toString(),QString("+1 415 555 0100"));QCOMPARE(byKind["phone"]["rule"].toString(),QString("phone"));
  QCOMPARE(byKind["phone"]["automatic"].toBool(),false);QCOMPARE(byKind["phone"]["lines"].toArray(),(QJsonArray{1}));QVERIFY(byKind["phone"]["covered"].toBool());
  QCOMPARE(byKind["list"]["rule"].toString(),QString("list.pattern.1"));QVERIFY(byKind["list"]["automatic"].toBool());
  const auto listed=report["words"].toObject();QCOMPARE(listed["total"].toInt(),int(input.run.candidates.size()));QCOMPARE(listed["omitted"].toInt(),0);
  const auto first=byKind["phone"]["words"].toArray().first().toInt();
  QCOMPARE(listed["list"].toArray().at(first).toObject()["text"].toString(),QString("+1"));
  QCOMPARE(report["check"].toObject()["automatic"].toArray(),(QJsonArray{"list"}));
  QVERIFY(!QJsonDocument(report).toJson().contains("\\\\d"));
  // A page past the word limit lists the lines around each match, and indexes still point into that list.
  falseAlarm::Input large=input;QString page;
  for(int line=0;line<falseAlarm::maximumWords/4+10;++line)page+=QStringLiteral("alpha beta gamma delta | ");
  page+="call +1 415 555 0100";
  large.run.candidates=words(page);large.run.matches=quickRedact::find(large.run.candidates,{"phone"});QCOMPARE(large.run.matches.size(),1);large.run.marks={{}};
  const auto trimmed=falseAlarm::build(large);const auto kept=trimmed["words"].toObject();
  QVERIFY(kept["omitted"].toInt()>0);QVERIFY(kept["listed"].toInt()<=13);
  const auto index=trimmed["findings"].toArray().first().toObject()["words"].toArray().first().toInt();
  QVERIFY(index>=0);QCOMPARE(kept["list"].toArray().at(index).toObject()["text"].toString(),QString("+1"));
 }
 // #1911: the second read of an uncertain token's line is matched apart from
 // the first. Side by side on one row the two readings would be one line:
 // SHORT_SHA=... read twice became a key. A token only the second read got
 // right is still found, and its marks are sized against its own read's words.
 void secondReadIsMatchedApart() {
  const auto twice=[](const QString& a,const QString& b,bool mark){
   QList<RecognizedWord> out{{a,QRect(0,0,int(a.size())*8,20),40,0}};
   out.append({b,QRect(1,1,int(b.size())*8,20),70,0,mark});
   return out;
  };
  // Ten hex digits a read: a doubled seven-digit one is too little run together to be a key (#1971).
  const QString sha=QStringLiteral("SHORT_SHA=")+QStringLiteral("2f6424a9c1");
  QCOMPARE(found(twice(sha,sha,false),all),QStringList{"key: "+sha+" "+sha});
  QCOMPARE(found(twice(sha,sha,true),all),QStringList{});
  const QString token=QStringLiteral("gh")+QStringLiteral("p_")+QStringLiteral("a1B2c3D4e5").repeated(3)+QStringLiteral("F6g7H8");
  const QString misread=QStringLiteral("gnp_")+QStringLiteral("a1B2c3D4e5").repeated(2);
  QCOMPARE(found(twice(misread,misread,true),all),QStringList{});
  const auto both=twice(misread,token,true);
  const auto matches=quickRedact::find(both,all);
  QCOMPARE(matches.size(),qsizetype(1));QCOMPARE(matches.first().words,QList<int>{1});
  QCOMPARE(matches.first().category,QStringLiteral("key"));
  // The second read is matched among the first read's other lines: a line of
  // a public key read again stays part of its PEM block, not a key.
  {const QString body=QStringLiteral("MIIBIjANBgkqhkiG9w0BAQEFAAOCAQ8AMIIBCgKCAQEAu1SU1LfVLPHCozMxH2Mo");
   QList<RecognizedWord> pem{{QStringLiteral("-----BEGIN"),QRect(0,0,80,20),90,0},{QStringLiteral("PUBLIC"),QRect(88,0,48,20),90,0},{QStringLiteral("KEY-----"),QRect(144,0,64,20),90,0},
                             {body.left(40)+QStringLiteral("§"),QRect(0,30,520,20),35,1},{QStringLiteral("-----END"),QRect(0,60,64,20),90,2},{QStringLiteral("PUBLIC"),QRect(72,60,48,20),90,2},{QStringLiteral("KEY-----"),QRect(128,60,64,20),90,2}};
   QCOMPARE(found(pem,all),QStringList{});
   pem.append({body,QRect(1,31,520,20),80,0,true});
   QCOMPARE(found(pem,all),QStringList{});}
  // Both reads right about the same token: one finding, not two (Sol on #1920).
  {const auto same=twice(token,token,true);
   QCOMPARE(found(same,all),QStringList{"key: "+token});}
  // A first-read match that wraps from the end of one row to the start of the
  // next spans a box over words it does not cover; a second-read match there
  // is its own finding (Sol on #1920).
  {auto wrapped=words(QStringLiteral("aaaaaaaaaaaaaaaaaaaaaaaa 123456 | 654321"));
   wrapped.append({QStringLiteral("111111"),QRect(60,0,48,20),70,0,true});
   wrapped.append({QStringLiteral("222222"),QRect(116,0,48,20),70,0,true});
   const auto result=quickRedact::find(wrapped,{"list"},patterns({R"(\d{6}\s\d{6})"}));
   QCOMPARE(found(wrapped,result),(QStringList{"list: 123456 654321","list: 111111 222222"}));}
  // A second read longer than a clipped first read reaches past its cover: both stay.
  {QList<RecognizedWord> clipped{{QStringLiteral("JIRA-123456789012"),QRect(0,0,136,20),40,0},{QStringLiteral("JIRA-123456789012345"),QRect(0,0,160,20),70,0,true}};
   QCOMPARE(found(clipped,quickRedact::find(clipped,{"list"},patterns({R"(JIRA-\d+)"}))),(QStringList{"list: JIRA-123456789012","list: JIRA-123456789012345"}));}
  // The first read's overlapping word is no neighbour of the second read's match.
  QImage image(400,40,QImage::Format_RGB32);image.fill(Qt::white);
  const auto boxes=quickRedact::markBoxes(both,matches.first(),image.rect(),image);
  QCOMPARE(boxes.size(),qsizetype(1));QVERIFY(boxes.first().mark.contains(both.at(1).rect));
 }
 void categoriesMatchTheirShapes_data() {
  QTest::addColumn<QString>("page");QTest::addColumn<QStringList>("categories");QTest::addColumn<QStringList>("expected");
  QTest::newRow("two phones on one line")<<"2125550100 4155550100"<<QStringList{"phone"}<<QStringList{"phone: 2125550100","phone: 4155550100"};
  const auto prefix=QString("gh")+"p_"+"aB3dE5fG7hJ9kL1mN3pQ"+"5rS7tU9vW1xY3zA5",tail=QString("q7Xb9Lr2Vt");
  QTest::newRow("wrapped token with valid prefix")<<prefix+" | "+tail<<all<<QStringList{"key: "+prefix+" "+tail};
  QTest::newRow("email after unrelated numeric line")<<"ALPHA BRAVO CHARLIE | SYNTHETIC TEXT 1428 | hello@example.test"<<QStringList{"email"}<<QStringList{"email: hello@example.test"};
  QTest::newRow("email after prose line")<<"Please email | john@example.com"<<QStringList{"email"}<<QStringList{"email: john@example.com"};
  QTest::newRow("email hard wrapped at terminal column")<<"ABCDEFGHIJKLMNO | PQRSTUVWXYZABCD | Contact john.sm | ith@example.com"<<QStringList{"email"}<<QStringList{"email: john.sm ith@example.com"};
  // #2964: every row of a mail list ends at the same right edge. "~~~~" stands for a column gap.
  for(const auto* end:{"14:56","2:56 PM","9:05pm","2:56 p.m.","2:56p.m.","9:05 a.m.","Dec 21","21 Dec","Mon","Yesterday","12/21/26","2026-12-21","42"})
   QTest::newRow(qPrintable(QStringLiteral("mail list rows that end in %1").arg(QLatin1String(end))))<<QStringLiteral("Emil Your parcel is on its way ~~~~ %1 | freya53@northmail.example Invoice ~~~~ %1 | lena_wexley@northmail.example ~~~~ %1 | Agnes Meeting notes from Monday ~~~~ %1").arg(QLatin1String(end))<<QStringList{"email"}<<QStringList{"email: freya53@northmail.example","email: lena_wexley@northmail.example"};
  // Neon on #2981: a name that is also a month or a number, wrapped at a mark of its address.
  QTest::newRow("an address wrapped at its marks after a column gap")<<"Email: ~~~~ jan | @example.com | Owner ~~~~ 1042 | @example.com | Email: ~~~~ jan. | kowalski@example.com | Email: ~~~~ may | .lin@example.com"<<QStringList{"email"}<<QStringList{"email: jan @example.com","email: 1042 @example.com","email: jan. kowalski@example.com","email: may .lin@example.com"};
  QTest::newRow("an address wrapped after a number")<<"ABCDEFGHIJKLMNO | PQRSTUVWXYZABCD | Contact jane.42 | ith@example.com"<<QStringList{"email"}<<QStringList{"email: jane.42 ith@example.com"};
  QTest::newRow("email")<<"Write to jane.doe+invoices@example.co.uk today"<<all<<QStringList{"email: jane.doe+invoices@example.co.uk"};
  // #1840: a word ended by a dot with a word space after it is not part of the address.
  QTest::newRow("a sentence before an address stays out")<<"Contact us. bob@example.com today"<<QStringList{"email"}<<QStringList{"email: bob@example.com"};
  QTest::newRow("email wrapped across lines")<<"Contact jane.doe@ | example.com for access"<<all<<QStringList{"email: jane.doe@ example.com"};
  QTest::newRow("international phone across words")<<"Call +44 20 7946 0958 now"<<all<<QStringList{"phone: +44 20 7946 0958"};
  QTest::newRow("national phone with parentheses")<<"Office (555) 123-4567 ext"<<all<<QStringList{"phone: (555) 123-4567"};
  QTest::newRow("phone with O and l confused")<<"Mobile 555 O12 34l7"<<all<<QStringList{"phone: 555 O12 34l7"};
  QTest::newRow("phone with S and B confused")<<"Dial 555 S1B 4567"<<all<<QStringList{"phone: 555 S1B 4567"};
  QTest::newRow("six digits are not a phone")<<"Ticket 123 456 closed"<<all<<QStringList{};
  QTest::newRow("a date is not a phone")<<"Released 2026-11-12 and 12/11/2026"<<all<<QStringList{};
  QTest::newRow("IPv4 with S and l confused")<<"Server 192.168.l.S0 answered"<<all<<QStringList{"ip: 192.168.l.S0"};
  QTest::newRow("IPv4 with a port")<<"Listening on 10.0.0.2:8443"<<all<<QStringList{"ip: 10.0.0.2:8443"};
  QTest::newRow("IPv6 compressed")<<"Route via 2001:db8::8a2e:370 here"<<all<<QStringList{"ip: 2001:db8::8a2e:370"};
  QTest::newRow("IPv6 with O confused")<<"Peer fe80::1ff:fe23:4567:89Oa up"<<all<<QStringList{"ip: fe80::1ff:fe23:4567:89Oa"};
  QTest::newRow("code scope and time are not IPv6")<<"std::vector at 12:30:45 a::b"<<all<<QStringList{};
  QTest::newRow("card in groups, Luhn valid")<<"Card 4111 1111 1111 1111 expires"<<all<<QStringList{"card: 4111 1111 1111 1111"};
  // #1820 acceptance: shapes found on real screens.
  QTest::newRow("AWS key after an equals sign")<<"export AWS_ACCESS_KEY_ID=AKIAIOSFODNN7EXAMPLE"<<all<<QStringList{"key: AWS_ACCESS_KEY_ID=AKIAIOSFODNN7EXAMPLE"};
  // The token's whole segment is covered, its identifier-like name too, as for any token (#1618).
  QTest::newRow("AWS key in quotes")<<"AWS_KEY = \"AKIAIOSFODNN7EXAMPLE\""<<all<<QStringList{"key: AWS_KEY = \"AKIAIOSFODNN7EXAMPLE\""};
  // #2825: a key's beginning as Tesseract misreads it, and words that begin the same way.
  {const auto id=QString("AK")+"TAQ7XWM2KD9RTP4VBN",wide=QString("AK")+"TIAQ7XWM2KD9RTP4VBN",body=QString("Vq8sTz3Lm_KdW9xRb2Yc");
   QTest::newRow("AWS key ID with its I read as T")<<"Key "+id+" here"<<all<<QStringList{"key: "+id};
   QTest::newRow("AWS key ID with its I read as T and I")<<"Key "+wide+" here"<<all<<QStringList{"key: "+wide};
   QTest::newRow("words that begin as a misread AWS key ID")<<"AKTA BRANDFARLIGT AKTARILAMAMAKTADIR AKTARILAMAMARKTADIR AKTIVITETSRAPPORT"<<all<<QStringList{};
   for(const auto* head:{"gipat-","glipat-"})QTest::newRow(qPrintable(QString("GitLab token read as ")+head))<<QString(head)+body<<all<<QStringList{"key: "+QString(head)+body};
   // #3339: small serif type loses the l, or it joins the g, and the head can come as two words. The same letters start ordinary text.
   const QStringList cut{"at-7hWqRt","2LmXc9V","bKd4sPz"};const auto whole=cut.join(QString()).sliced(3);
   for(const auto& read:{"gpat-"+whole,"dpat-"+whole,"gpat-7hWqRt2L."+whole.sliced(8),"gp "+cut.join(' '),"dp "+cut.join(' ')})
    QTest::newRow(qPrintable("GitLab token read without its l: "+read.first(15)+read.last(9)))<<"token "+read+" here"<<all<<QStringList{"key: "+read+" here"};
   // Neon on #3466: "_" and "-" are body characters too, and the next word is no part of the body.
   for(const auto* own:{"_7hWqRt2LmXc9VbKd4sP","-7hWqRt2LmXc9VbKd4sP","7hWqRt2Lm_Xc9VbKd4sP"})
    QTest::newRow(qPrintable(QString("GitLab token without its l, before a long word: ")+own))<<QString("token gpat-")+own+" configuration"<<all<<QStringList{QString("key: gpat-")+own+" configuration"};
   QTest::newRow("words that begin as a GitLab token without its l")<<"the gp at-risk register lists 214 Patients | see gp at-home Visits Monday 14 May | gpat-2026-question-paper-with-Answers | gpat-Installation-Guide-v2-2026 | gpat-7hWqRt2L -question-paper-with-Answers"<<all<<QStringList{};
   QTest::newRow("names that begin nearly as a GitLab token")<<"gift-wrapping-service-guide-2026 gipatch-Harbor-Lantern-2026"<<all<<QStringList{};
   QTest::newRow("Slack token of zeros, read in pieces")<<QString("xo")+"xb -000000000000- 000000000000 -"+QString(24,'c')<<all<<QStringList{QString("key: xo")+"xb -000000000000- 000000000000 -"+QString(24,'c')};}
  {const auto token=QString("gh")+"p_"+QString("aB3dE5fG7hJ9kL1mN3pQ5rS7tU9vW1xY3z5A");
   QTest::newRow("GitHub token inside a URL")<<"git clone https://"+token+"@github.com/example/acme-build-7.git"<<QStringList{"key"}<<QStringList{"key: https://"+token+"@github.com/example/acme-build-7.git"};}
  QTest::newRow("dashed cards in a table")<<"Visa 4111-1111-1111-1111 | MC 5555-5555-5555-4444"<<QStringList{"card"}<<QStringList{"card: 4111-1111-1111-1111","card: 5555-5555-5555-4444"};
  QTest::newRow("card with en dashes and a minus sign")<<QString("Visa 4111\u20131111\u20131111\u20131111 MC 5555\u22125555\u22125555\u22124444")<<QStringList{"card"}<<QStringList{QString("card: 4111\u20131111\u20131111\u20131111"),QString("card: 5555\u22125555\u22125555\u22124444")};
  QTest::newRow("card inside a CSV row")<<"2,5555-5555-5555-4444,5.00,21/11/2026"<<all<<QStringList{"card: 2,5555-5555-5555-4444,5.00,21/11/2026"};
  QTest::newRow("email in quotes")<<"OWNER = \"ops-alerts@example.com\""<<all<<QStringList{"email: \"ops-alerts@example.com\""};
  {// An editor's soft wrap: equal-width lines, the first after "token:".
   // Built in pieces so no JWT-shaped literal sits in the source (the repository's secret scan).
   const QString jwt=QString("e")+"yJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9."+"e"+"yJzdWIiOiIxMjM0NTY3ODkwIiwibmFtZSI6IkV4YW1wbGUifQ."+"SflKxwRJSMeKKF2QT4fwpMeJf36POk6yJV_adQssw5c";
   const auto a=jwt.left(44),b=jwt.mid(44,44),c=jwt.mid(88);
   QTest::newRow("JWT wrapped over three lines")<<"token: "+a+" | "+b+" | "+c<<QStringList{"key"}<<QStringList{"key: "+a+" "+b+" "+c};}
  // Sol on #1826 (S19): a token ending its line takes no ordinary words from the next line.
  QTest::newRow("a token takes no short next line")<<"SECRET 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a | id42 ok | INFO 200"<<QStringList{"key"}<<QStringList{"key: SECRET 9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a"};
  // Sol on #1826: a prefix inside a URL path needs a digit in its body.
  QTest::newRow("a URL slug is not a token")<<"see https://docs.example.test/glagent-installation-guide"<<QStringList{"key"}<<QStringList{};
  QTest::newRow("an email after an em dash")<<QString("Write \u2014alice@example.com now")<<all<<QStringList{QString("email: \u2014alice@example.com")};
  QTest::newRow("two phones joined by an em dash")<<QString("Call 202-555-0143\u2014415-555-0100")<<all<<QStringList{QString("phone: 202-555-0143\u2014415-555-0100")};
  QTest::newRow("a dialling prefix is not a card")<<"Call 0044 207946 0958 now"<<all<<QStringList{"phone: 0044 207946 0958"};
  // #1939 (#1931 fuzz group 2): a card beside another number on its row is still found.
  QTest::newRow("a card after a reference number")<<"Reference 12 4111 1111 1111 1111"<<QStringList{"card"}<<QStringList{"card: 4111 1111 1111 1111"};
  QTest::newRow("a card before its expiry and CVC")<<"4242 4242 4242 4242 12 / 34 123"<<QStringList{"card"}<<QStringList{"card: 4242 4242 4242 4242"};
  QTest::newRow("a card after an editor line number")<<"17 4111 1111 1111 1111"<<QStringList{"card"}<<QStringList{"card: 4111 1111 1111 1111"};
  QTest::newRow("a card after two short numbers")<<"12 34 4111 1111 1111 1111"<<QStringList{"card"}<<QStringList{"card: 4111 1111 1111 1111"};
  QTest::newRow("a card after a phone number")<<"Ada 202-555-0143 5555 5555 5555 4444"<<all<<QStringList{"phone: 202-555-0143","card: 5555 5555 5555 4444"};
  // #3667: whatever number stands one space beside a large issuer's card.
  QTest::newRow("a card before its security code")<<"Ada 4111 1111 1111 1111 123 paid | Bob 3782 822463 10005 1234 paid"<<QStringList{"card"}<<QStringList{"card: 4111 1111 1111 1111","card: 3782 822463 10005"};
  QTest::newRow("a card before a price or a group of four")<<"5555 5555 5555 4444 49.90 | 4111 1111 1111 1111 2026 | 6011 0009 9013 9424 99"<<QStringList{"card"}<<QStringList{"card: 5555 5555 5555 4444","card: 4111 1111 1111 1111","card: 6011 0009 9013 9424"};
  QTest::newRow("a card after a group of four")<<"0815 4111 1111 1111 1111 x"<<QStringList{"card"}<<QStringList{"card: 4111 1111 1111 1111"};
  QTest::newRow("a card before an IP address")<<"4111 1111 1111 1111 203.0.113.250:8443"<<all<<QStringList{"card: 4111 1111 1111 1111","ip: 203.0.113.250:8443"};
  QTest::newRow("a card read together with an IP address")<<"4111 1111 1111 1111203.0.113.250:8443 x | 5105105105105100198.51.100.42 x | 51051051051051002001:db8::1f x"<<all
   <<QStringList{"card: 4111 1111 1111 1111203.0.113.250:8443","card: 5105105105105100198.51.100.42","card: 51051051051051002001:db8::1f"};
  QTest::newRow("an IP address read together with a card, addresses only")<<"4111 1111 1111 1111203.0.113.250:8443 x"<<QStringList{"ip"}<<QStringList{"ip: 1111203.0.113.250:8443"};
  // The first groups pass the card check with the number before them: the card's last group is covered too.
  QTest::newRow("a number before a card passes the card check with it")<<"1111 4111 1111 1111 1111 x | 1111 4111 1111 1111 1111203.0.113.250 x"<<QStringList{"card"}
   <<QStringList{"card: 1111 4111 1111 1111 1111","card: 1111 4111 1111 1111 1111203.0.113.250"};
  QTest::newRow("a card read together with an IPv6 address that starts with letters")<<"51051051051051002a00:1450::1 x | 4111 1111 1111 1111fe80::1/64 x"<<QStringList{"card"}
   <<QStringList{"card: 51051051051051002a00:1450::1","card: 4111 1111 1111 1111fe80::1/64"};
  QTest::newRow("that IPv6 address, addresses only")<<"4111 1111 1111 1111fe80::1 x"<<QStringList{"ip"}<<QStringList{"ip: 1111fe80::1"};
  QTest::newRow("a card read together with its own machine's address")<<"4111 1111 1111 1111127.0.0.1 x"<<QStringList{"card"}<<QStringList{"card: 4111 1111 1111 1111127.0.0.1"};
  QTest::newRow("its own machine's address, addresses only")<<"4111 1111 1111 1111127.0.0.1 x"<<QStringList{"ip"}<<QStringList{};
  QTest::newRow("a card with dashes, and a comma after the address")<<"4111-1111-1111-1111203.0.113.250:8443, x"<<QStringList{"card"}<<QStringList{"card: 4111-1111-1111-1111203.0.113.250:8443,"};
  // An address read as one word with the first group, or with the number before the card, takes that word only.
  QTest::newRow("a card right after an address")<<"alice@example.com|4111 1111 1111 1111 x"<<all<<QStringList{"email: alice@example.com|4111","card: 1111 1111 1111"};
  QTest::newRow("a number and a card right after an address")<<"alice@example.com|1111 4111 1111 1111 1111 x | alice@example.com|1111 4111 1111 1111 1111203.0.113.250 x"<<all
   <<QStringList{"email: alice@example.com|1111","card: 4111 1111 1111 1111","email: alice@example.com|1111","card: 4111 1111 1111 1111203.0.113.250"};
  QTest::newRow("a long number before an IP address is no card")<<"4111 1111 1111 1112203.0.113.250 x | 1234203.0.113.250 x"<<QStringList{"card","ip"}<<QStringList{};
  // #2076: a UPS tracking number whose "1Z" recognition read as "12" is no card; cards numbered from 1
  // (UATP's 15 digits, Indonesia's GPN 1946… with 16) still are, and a card label still takes the 18 digits.
  QTest::newRow("a UPS tracking number read as digits is no card")<<"Tracking 128505239413052898 | 124720166656432305"<<QStringList{"card"}<<QStringList{};
  QTest::newRow("cards numbered from 1 are cards")<<"Airline 1234 567890 12347 | Debit 1946 3400 0000 0005"<<QStringList{"card"}<<QStringList{"card: 1234 567890 12347","card: 1946 3400 0000 0005"};
  QTest::newRow("a labelled 18-digit number is a card")<<"Card: 128505239413052898"<<QStringList{"card"}<<QStringList{"card: 128505239413052898"};
  QTest::newRow("a tracking number holds no card")<<"Tracking 5744 7621 6827 5217 60 and 9400 1527 3806 7569 1933 50"<<QStringList{"card"}<<QStringList{};
  QTest::newRow("a tracking number after an order number holds no card")<<"13 43358981 5762 9815 7175 3077 6995 30"<<QStringList{"card"}<<QStringList{};
  QTest::newRow("an EAN after a date holds no card")<<"2026-11-22 1043533606843 12"<<QStringList{"card"}<<QStringList{};
  // A table's full rows read as one wrapped block: each row's card is found, without the next row's number.
  QTest::newRow("cards that end the rows of a table")<<"18 Sam +82 10-8045-8908 5294 2317 5284 0376 | 19 Ann +82 10-8045-8909 5219 7028 4410 6663 | 20 Bob +82 10-8045-8910 4444 6185 9101 3565"<<QStringList{"card"}
   <<QStringList{"card: 5294 2317 5284 0376","card: 5219 7028 4410 6663","card: 4444 6185 9101 3565"};
  QTest::newRow("a card after a signed amount")<<"Refund -123 38520000023237"<<QStringList{"card"}<<QStringList{"card: 38520000023237"};
  QTest::newRow("a diff's card with a three-digit first group")<<"-411 11111 1111 1111"<<QStringList{"card"}<<QStringList{"card: -411 11111 1111 1111"};
  // Sol on #1957: a phone between a CSV-glued address and a key keeps its middle.
  QTest::newRow("a phone between an address and a key")<<"alice@example.com,+1 202 555 0143(postgres://app:"+QString("12@34")+"@db.test/app)"<<QStringList{"email","phone","key"}
   <<QStringList{"email: alice@example.com,+1","phone: 202 555","key: 0143(postgres://app:"+QString("12@34")+"@db.test/app)"};
  QTest::newRow("cards in a diff")<<"-5493-9997-9808-2174 | +4111 1111 1111 1111 | {+5555-5555-5555-4444+}"<<QStringList{"card"}<<QStringList{"card: -5493-9997-9808-2174","card: +4111 1111 1111 1111","card: {+5555-5555-5555-4444+}"};
  QTest::newRow("a dashed card right after a phone")<<"+49 (0)30 6729 7202 5308-0894-0241-1905 Lyon"<<QStringList{"card"}<<QStringList{"card: 5308-0894-0241-1905"};
  QTest::newRow("a card right after a phone ending in four digits")<<"+39 380 719 1173 6011 9949 4130 7983 Porto"<<QStringList{"card"}<<QStringList{"card: 6011 9949 4130 7983"};
  QTest::newRow("a number after a dash is no card")<<"ID 12-4111111111111111"<<QStringList{"card"}<<QStringList{};
  // Sol on #1957: what the old rule covered stays covered.
  QTest::newRow("a card with a digit moved between its groups")<<"4111 111 11111 1111 | 4111 11 111111 1111 | 411 11111 1111 1111"<<QStringList{"card"}<<QStringList{"card: 4111 111 11111 1111","card: 4111 11 111111 1111","card: 411 11111 1111 1111"};
  QTest::newRow("a card read with its last digits split off")<<"25285945833551 94"<<QStringList{"card"}<<QStringList{"card: 25285945833551 94"};
  QTest::newRow("a card read with its groups joined, in either order")<<"4111 111111111111 | 411111111111 1111"<<QStringList{"card"}<<QStringList{"card: 4111 111111111111","card: 411111111111 1111"};
  QTest::newRow("an EAN before a date is no card")<<"6253096961579 2026-12-23"<<QStringList{"card"}<<QStringList{};
  QTest::newRow("an order number after a spaced colon is no phone")<<"Order : #10234567"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a phone after a spaced colon and a hash is a phone")<<"Phone : #2125550100"<<QStringList{"phone"}<<QStringList{"phone: #2125550100"};
  QTest::newRow("a receipt number after a time is no phone")<<"13/11/2026 19:54:46 #4091291"<<all<<QStringList{};
  QTest::newRow("an account number that is a phone is a phone")<<"Account #2125550100"<<QStringList{"phone"}<<QStringList{"phone: #2125550100"};
  QTest::newRow("an Australian mobile before a card")<<"0412 007 273 4344519822181521"<<all<<QStringList{"phone: 0412 007 273","card: 4344519822181521"};
  QTest::newRow("a card after a long number and before a year")<<"12345678901234567 4111 1111 1111 1111 2026"<<QStringList{"card"}<<QStringList{"card: 4111 1111 1111 1111"};
  QTest::newRow("a phone before a month is a phone")<<"Call 202-555-0143 Nov 22"<<QStringList{"phone"}<<QStringList{"phone: 202-555-0143"};
  QTest::newRow("a phone after a slash is a phone")<<"Phone/202-555-0143"<<QStringList{"phone"}<<QStringList{"phone: Phone/202-555-0143"};
  // #1975: a "#" number after any other word is a run's or an order's number.
  QTest::newRow("a workflow run's number is no phone")<<"12:31 PM EST helpers #1714797062 master 1m 15s"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("an order's number after its status is no phone")<<"Ordered Delivered #523878536 Shopping"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a phone after a hash is a phone")<<"Phone #202-555-0143 Telefon #2125550100"<<QStringList{"phone"}<<QStringList{"phone: #202-555-0143","phone: #2125550100"};
  QTest::newRow("a phone after Total: or a product's slash is a phone")<<"Total: 2125550100 | Mobile/2025550143"<<QStringList{"phone"}<<QStringList{"phone: 2125550100","phone: Mobile/2025550143"};
  QTest::newRow("a labelled card keeps the earlier rule")<<"Card: 4110 4111 4112 4113"<<QStringList{"card"}<<QStringList{"card: 4110 4111 4112 4113"};
  QTest::newRow("a full-width card label counts too")<<QString("\uFF23\uFF41\uFF52\uFF44: 4110 4111 4112 4113")<<QStringList{"card"}<<QStringList{"card: 4110 4111 4112 4113"};
  QTest::newRow("an IPv6 address in two-digit groups with a port")<<"[02:1a:2b:ff:fe:3c:4d:5e]:443"<<QStringList{"ip"}<<QStringList{"ip: [02:1a:2b:ff:fe:3c:4d:5e]:443"};
  QTest::newRow("an address split after a dot")<<"LISTEN 148.98.250. 123:443"<<QStringList{"ip"}<<QStringList{"ip: 148.98.250. 123:443"};
  QTest::newRow("a phone after Total: is a phone")<<"Total: +1 202 555 0143"<<QStringList{"phone"}<<QStringList{"phone: +1 202 555 0143"};
  QTest::newRow("an address and a stray dotted number")<<"IP 192.0.2.1 .5"<<QStringList{"ip"}<<QStringList{"ip: 192.0.2.1"};
  QTest::newRow("an IPv6 address with an IPv4 tail")<<"Host 2001:db8:0:0:0:0:192.0.2.1"<<QStringList{"ip"}<<QStringList{"ip: 2001:db8:0:0:0:0:192.0.2.1"};
  // #1975: loopback and unspecified addresses name no host; a LAN address beside them still counts.
  QTest::newRow("loopback in eight two-digit groups is no address")<<"IPv6 [00:00:00:00:00:00:00:01]"<<QStringList{"ip"}<<QStringList{};
  QTest::newRow("a loopback address with a port is no address")<<"Servers localhost http://127.0.0.1:8000 and 10.0.4.17:8000"<<QStringList{"ip"}<<QStringList{"ip: 10.0.4.17:8000"};
  QTest::newRow("the unspecified IPv6 address in full is no address")<<"bind 0:0:0:0:0:0:0:0 port 80"<<QStringList{"ip"}<<QStringList{};
  QTest::newRow("a loopback network prefix is no address")<<"route 127.0.0.0/8 dev lo"<<QStringList{"ip"}<<QStringList{};
  QTest::newRow("an address after 127 in its own octets stays")<<"host 172.127.0.1 up"<<QStringList{"ip"}<<QStringList{"ip: 172.127.0.1"};
  QTest::newRow("two cards in a row")<<"4111 1111 1111 1111 5555 5555 5555 4444"<<QStringList{"card"}<<QStringList{"card: 4111 1111 1111 1111","card: 5555 5555 5555 4444"};
  // #1939 (groups 5 and 12): counted rows, dates and counts are no cards or phones.
  QTest::newRow("a calendar week is no card or phone")<<"19 20 21 22 23 24 25"<<all<<QStringList{};
  QTest::newRow("a calendar week after its week number")<<"47 23 24 25 26 27 28 29"<<all<<QStringList{};
  QTest::newRow("a month's last days and the next grid's first are no phone")<<"16 17 18 17 and 23 24 25 24"<<all<<QStringList{};
  QTest::newRow("a partial week after its week number is no phone")<<"48 28 29 30"<<all<<QStringList{};
  QTest::newRow("calendar rows read as wrapped are no phone")<<"12 13 14 15 16 17 18 | 17 18 19 20 21 22 23 | 24 25 26 27 28 29 30"<<all<<QStringList{};
  QTest::newRow("a phone in pairs is a phone")<<"Tel 06 12 34 56 78 | Tel 06 12 13 14 78 | Tel +33 6 12 13 14 78 | Tel 06 42 43 44 36 | Tel 06 12 13 14 08"<<all<<QStringList{"phone: 06 12 34 56 78","phone: 06 12 13 14 78","phone: +33 6 12 13 14 78","phone: 06 42 43 44 36","phone: 06 12 13 14 08"};
  QTest::newRow("year headers are no card or phone")<<"2023 2024 2025 2026"<<all<<QStringList{};
  QTest::newRow("axis ticks are no phone")<<"0 20 40 60 80 100"<<all<<QStringList{};
  // #3028: the engine reads a digit twice.
  QTest::newRow("a card with a digit read twice")<<"on the card 6011 00009 9013 9424. The door"<<all<<QStringList{"card: 6011 00009 9013 9424."};
  QTest::newRow("a digit read twice in the first or the last group")<<"66011 0009 9013 9424 | 6011-0009-9013-94224"<<QStringList{"card"}<<QStringList{"card: 66011 0009 9013 9424","card: 6011-0009-9013-94224"};
  QTest::newRow("a digit too many that is no double, or no card without it")<<"6011 00049 9013 9424 | 6011 00009 9013 9425 | 5744 7621 6827 5217 66"<<QStringList{"card"}<<QStringList{};
  QTest::newRow("rows of round numbers and years are no card with a digit read twice")<<"2023 20244 2025 2026 | 2000 2500 3000 35000 | 3000 3100 3200 33000 | 1000 2100 4200 45000"<<QStringList{"card"}<<QStringList{};
  QTest::newRow("a digit read twice in a card of 15 digits")<<"3782 8222463 10005"<<QStringList{"card"}<<QStringList{"card: 3782 8222463 10005"};
  QTest::newRow("a digit read twice in a labelled card")<<"Card: 6011 00009 9013 9424"<<QStringList{"card"}<<QStringList{"card: 6011 00009 9013 9424"};
  QTest::newRow("all zeros is no card")<<"0000 0000 0000 0000"<<QStringList{"card"}<<QStringList{};
  QTest::newRow("a screenshot name is no card or phone")<<"Screenshot From 2026-11-22 14-03-57.png"<<all<<QStringList{};
  // #2076: put.gd's own capture names, as its History window and QR dialog show them, and a date with
  // its time in the other ways files and logs print one.
  QTest::newRow("put.gd's capture names are no phone")<<"QR code: Text-2026-11-24-21-54-26.txt | Text- 2026-11-24-21-54-26 | Capture 2026-11-24-21-54-26.png | 2026-11-24-21-54"<<all<<QStringList{};
  QTest::newRow("a date and time in any separator style is no phone")
   <<"2026-11-24 21.54.26 | 2026-11-24 21 54 26 | 2026.11.24-21.54.26 | 2026/11/24 21-54-26 | 2026 11 24 21 54 26 | 20261124-215426 | IMG 20261124 215426.jpg | 24/11/2026 21-54-26 | 24.11.2026 21.54 | 24-11-2026 21 54 | 11-24-2026 21-54-26 | 11.24.2026 21.54 | 2026-11-24-215426 | 2026-11-24 2154 | 24.11.2026 21-54-26-123"
   <<all<<QStringList{};
  QTest::newRow("a timestamp with milliseconds is no card")<<"Screenshot 2026-11-24-21-54-26-123.png"<<QStringList{"card","phone"}<<QStringList{};
  // A phone whose digits only could be a date stays one: a compact date, a spaced date without its
  // spaced minutes, no real month, day or hour. A phone after a date is found whole.
  QTest::newRow("a phone shaped almost as a date and time is a phone")
   <<"Tel 20261124 | Tel 1960 11 24 21 | Tel 2026 11 24 2154 | Tel 2026-13-24-21-54-26 | Tel 2026-11-24-24-54-26 | Updated 2026-11-24 202 555 0143 | Tel 06-12-34-56-78"
   <<QStringList{"phone"}<<QStringList{"phone: 20261124","phone: 1960 11 24 21","phone: 2026 11 24 2154","phone: 2026-13-24-21-54-26","phone: 2026-11-24-24-54-26","phone: 202 555 0143","phone: 06-12-34-56-78"};
  // Sol on #2078: numbers that do collide with a timestamp's shape. A day-first date needs its minutes, a
  // fraction of a second has three or six digits, a date is only a timestamp where the number ends,
  // and a date is a real one.
  QTest::newRow("a phone that collides with a timestamp's shape is a phone")
   <<"Tel 06-12-2026-21 | Tel 06-12-2026 78 | Updated 2026-11-24 06 12 34 56 78 | Tel 2026-02-31-21-54-26"
   <<QStringList{"phone"}<<QStringList{"phone: 06-12-2026-21","phone: 06-12-2026 78","phone: 06 12 34 56 78","phone: 2026-02-31-21-54-26"};
  QTest::newRow("a phone after a slashed date is no fraction of a second")<<"Updated 2026/11/24 21-54-26-12"<<QStringList{"phone"}<<QStringList{"phone: 2026/11/24 21-54-26-12"};
  QTest::newRow("a timestamp before another number gives no phone")<<"20261124 215426 1234"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a phone after a compact timestamp is a phone")<<"20261124 215426 555-0123"<<QStringList{"phone"}<<QStringList{"phone: 555-0123"};
  QTest::newRow("a timestamp before another field is no phone")<<"2026-11-24-21-54-26 1234 | Updated 2026-11-24 21-54-26 1234"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a compact timestamp is no card")<<"Run 20261124215421 done | Run 20261124215421009 done"<<QStringList{"card","phone"}<<QStringList{};
  // #2076: process IDs, setting counts, versions and file sizes on real screens are no phone numbers;
  // a phone in the same places still is.
  QTest::newRow("a process ID and setting counts are no phone")<<"kwin_wayland_wrapper[1445660]: | audit: pid=3945093 auid=4294967295 ses=4294967295"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a phone setting or bracket stays a phone")<<"tel=2025550143 | msisdn=2125550100 | Call [202-555-0143] | Call[202-555-0143] | ph=2025550143 | phone-work=2025550143 | mobileNo=2025550143"<<QStringList{"phone"}
   <<QStringList{"phone: tel=2025550143","phone: msisdn=2125550100","phone: [202-555-0143]","phone: Call[202-555-0143]","phone: ph=2025550143","phone: phone-work=2025550143","phone: mobileNo=2025550143"};
  QTest::newRow("a phone after a setting's count is a phone")<<"pid=1234 2025550143 | pid=123456 2025550143 | pid=(202) 555-0143"<<QStringList{"phone"}<<QStringList{"phone: 2025550143","phone: 2025550143","phone: pid=(202) 555-0143"};
  QTest::newRow("a phone in a setting or bracket that names none is a phone")<<"port=+442079460958 | code=202-555-0143 | phone.pid=2025550143 | Call[2025550143]: | Tlf[2025550143]: | ph.pid=2025550143 | count=202-555-0143 | emergencyContact[2025550143]:"<<QStringList{"phone"}
   <<QStringList{"phone: port=+442079460958","phone: code=202-555-0143","phone: phone.pid=2025550143","phone: Call[2025550143]:","phone: Tlf[2025550143]:","phone: ph.pid=2025550143","phone: count=202-555-0143","phone: emergencyContact[2025550143]:"};
  QTest::newRow("a labelled phone with a dotted tail is a phone")<<"Tel 44 20.7946.0958 | Tel=44 20.7946.0958 | 5550123 26.10.7058"<<QStringList{"phone"}<<QStringList{"phone: 44 20.7946.0958","phone: Tel=44 20.7946.0958","phone: 5550123 26.10.7058"};
  QTest::newRow("a phone in an ls -l file name is a phone")<<"-rw-r--r-- 1 lab lab 42 Oct 27 04:02 5550123 2026-10-27"<<QStringList{"phone"}<<QStringList{"phone: 5550123 2026-10-27"};
  QTest::newRow("a dotted international phone is a phone")<<"Tel +44.20.7946.0958"<<QStringList{"phone"}<<QStringList{"phone: +44.20.7946.0958"};
  QTest::newRow("a phone before a date outside ls -l is a phone")<<"Tel 5550123 2026-10-27"<<QStringList{"phone"}<<QStringList{"phone: 5550123 2026-10-27"};
  QTest::newRow("a ZIP code beside a build number is no phone")<<"67598 26.0909.7058 | 29885 26.1022.6582"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a phone with dots is still a phone")<<"Tel 202.555.0143 | Tel 06.12.34.56.78"<<QStringList{"phone"}<<QStringList{"phone: 202.555.0143","phone: 06.12.34.56.78"};
  QTest::newRow("a file size before an ISO date is no phone")<<"-rw-r--r-- 1 lab lab 2461343 2026-10-27 04:02 backup.tar.gz"<<all<<QStringList{};
  QTest::newRow("a phone after a slashed date is a phone")<<"Updated 2026/11/24 0612345678"<<QStringList{"phone"}<<QStringList{"phone: 2026/11/24 0612345678"};
  QTest::newRow("a browser build date is no phone")<<"Mozilla/5.0 (X11; Linux x86_64; rv:120.0) Gecko/20100101 Firefox/120.0"<<all<<QStringList{};
  QTest::newRow("an order number is no phone")<<"Order #10234567 shipped"<<all<<QStringList{};
  // CodeRabbit on #1957: an order number with its "#" read apart; phones an exemption must not take.
  QTest::newRow("an order number after a lone hash is no phone")<<"Order # 10234567 shipped | Order \uFF03 10234568 shipped"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a diff's added year row is no phone")<<"+2023 2024 2025"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("an international phone with counted groups is a phone")<<"Call +44 20 21 22 23 24"<<QStringList{"phone"}<<QStringList{"phone: +44 20 21 22 23 24"};
  QTest::newRow("a phone with its area code in parentheses is a phone")<<"Tel. (030) 123 234"<<QStringList{"phone"}<<QStringList{"phone: (030) 123 234"};
  QTest::newRow("a wrapped card after a row number")<<"18 4111 1111 | 1111 1111 xx | xxxxxxxxxxxx"<<QStringList{"card"}<<QStringList{"card: 4111 1111 1111 1111"};
  QTest::newRow("status and size in a web server's log are no phone")<<"10.0.0.7 - - [21/Dec/2026:23:14:05 +0000] \"GET /login HTTP/1.1\" 200 39653 \"-\" | \"GET /a HTTP/2\" 304 1163765 | GET /b HTTP/1.0\u201d 404 12345678"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("status and size read as one")<<"\"GET /report HTTP/1.1\" 40469525"<<QStringList{"phone"}<<QStringList{};
  // Rows of one width look wrapped, so the size and the next row's status can read as one number.
  QTest::newRow("a size at the end of a row, a status at the start of the next")<<"\"GET /index HTTP/1.1\" 200 55639 | 200 \"GET /about HTTP/1.1\" 17203 | \"GET /items HTTP/1.1\" 304 41156"<<QStringList{"phone"}<<QStringList{};
  // Neon on #2961: a phone in the next pane, a labelled one, and one after a protocol's name in a sentence.
  QTest::newRow("a phone beside a request is a phone")<<"\"GET /a HTTP/1.1\" Tel:415 5550199 | \"GET /b HTTP/1.1\" (415 5550199) | Use HTTP/2 415 5550199"<<QStringList{"phone"}<<QStringList{"phone: Tel:415 5550199","phone: (415 5550199)","phone: HTTP/2 415 5550199"};
  QTest::newRow("a phone after the status and size")<<"192.0.2.7 - - [21/Dec/2026:22:32:51] \"GET /call HTTP/1.1\" 200 39653 415 555 0143 | \"GET /a HTTP/2\"404 5120 0415 555 0142 done | \"GET /b HTTP/1.1\" 202 555 0143 ok | \"GET /d HTTP/2\" 304 350020 7946 0137"<<QStringList{"phone"}<<QStringList{"phone: 415 555 0143","phone: 0415 555 0142","phone: 202 555 0143","phone: 304 350020 7946"};
  // Neon on #3372: an address, a version, a date or another number after a phone right after a request takes nothing from it.
  QTest::newRow("a phone right after a request, then another number")<<"\"GET /a HTTP/1.1\" 202 555 0143 10.12.34.56 | \"GET /b HTTP/1.1\" 202 555 0142 26.1112.46 | \"GET /c HTTP/1.1\" 202 555 0144 2026-12-23 | \"GET /d HTTP/1.1\" 202 555 0145 512 617"<<QStringList{"ip","phone"}<<QStringList{"phone: 202 555 0143","ip: 10.12.34.56","phone: 202 555 0142","phone: 202 555 0144","phone: 202 555 0145 512"};
  QTest::newRow("a phone after the status and size, then another field")<<"\"GET /a HTTP/1.1\" 200 39653 415 555 0143 192.0.2.7 | \"GET /b HTTP/1.1\" 200 39653 415 555 0144 120ms | \"GET /c HTTP/1.1\" 200 39653 415 555 0145 2026-12-23 | \"GET /d HTTP/1.1\" 200 39653 06 12 34 56 78"<<QStringList{"ip","phone"}<<QStringList{"phone: 415 555 0143","ip: 192.0.2.7","phone: 415 555 0144","phone: 415 555 0145","phone: 06 12 34 56 78"};
  QTest::newRow("a phone that begins in the size, then an address")<<"\"GET /a HTTP/2\" 304 350020 7946 0137 192.0.2.7"<<QStringList{"phone"}<<QStringList{"phone: 304 350020 7946"};
  QTest::newRow("a phone on the line after a request")<<"\"GET / HTTP/1.1\" | 202 5550143 98765432101"<<QStringList{"phone"}<<QStringList{"phone: 202 5550143"};
  QTest::newRow("a phone after a request is a phone")<<"\"GET /call HTTP/1.1\" 202 555 0143"<<QStringList{"phone"}<<QStringList{"phone: 202 555 0143"};
  QTest::newRow("a number like a status and a size elsewhere is a phone")<<"Call 200 3965312"<<QStringList{"phone"}<<QStringList{"phone: 200 3965312"};
  QTest::newRow("a file size in ls -l is no phone")<<"-rw-r--r-- 1 alice alice 12345678 Nov 22 12:00 big.iso"<<all<<QStringList{};
  QTest::newRow("a phone in a pane beside a free row is a phone")<<"Swap: 5953869 Telefon: +49 151 2083 0585"<<QStringList{"phone"}<<QStringList{"phone: 5953869","phone: +49 151 2083 0585"};
  // #2085: order IDs and SKUs with a letter prefix, CSV cells and spreadsheet amounts on real screens
  // (#2076's sweep) are no phone numbers; a phone beside them still is.
  QTest::newRow("letter-prefixed order IDs and SKUs are no phone")<<"SO-202690544 | S0-202624602 | SO0-202670695 | (SO-202618505 | 13_|SO-202657843 | B673-4266 | Bi57-3100 | S0- 202673556, | SO- 202641643"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a SKU that recognition split after its first digit is no phone")<<"CUST-242153 B6 73-4266 6"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a phone after a short S or B word is a phone")<<"Office B1 555-201-3344 | Suite B6 555-0143 | Tel: BI5 555-0143 | SO2 555 0143 | Unit S4 202-555-0143"<<QStringList{"phone"}
   <<QStringList{"phone: B1 555-201-3344","phone: B6 555-0143","phone: 555-0143","phone: 555 0143","phone: S4 202-555-0143"};
  QTest::newRow("a labelled phone with a misread first digit is a phone")<<"Tel: B6 73-4266 | Phone B6 73-4266 | Tel S12-3456 | Tel : B6 73-4266"<<QStringList{"phone"}<<QStringList{"phone: B6 73-4266","phone: B6 73-4266","phone: S12-3456","phone: B6 73-4266"};
  QTest::newRow("comma-joined CSV cells are no phone")<<"SO-202624602,2026-11-09,2026-11-10 | S0-202690544, | B673-4266,6,268.09,1869.96, | CUST-436452,A496-2133,8,126.97,8734.18"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("spreadsheet amounts side by side are no phone")<<"446.41 16406.68 | 889 2601.65 | 2 507.49 4251.24"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a phone beside order IDs and CSV cells is a phone")
   <<"SO-202690544 +1 (555) 201-3344 | B673-4266 555-201-3344 | Ada,+44 20 7946 0958,ada@example.com | Ben,555-201-3344,ben@example.com | SO-202624602,+33 6 12 34 56 78, | Tel O20 7946 0958 | Call l-800-555-0199 | Tel 555 0143 12.50 | Tel 020 7946 09.58 | Tel- 555 0143 | Tel +81 90-1234-5678"
   <<QStringList{"phone"}
   <<QStringList{"phone: +1 (555) 201-3344","phone: 555-201-3344","phone: Ada,+44 20 7946 0958,ada@example.com","phone: Ben,555-201-3344,ben@example.com","phone: SO-202624602,+33 6 12 34 56 78,","phone: O20 7946 0958","phone: l-800-555-0199","phone: 555 0143 12.50","phone: 020 7946 09.58","phone: 555 0143","phone: +81 90-1234-5678"};
  // Sol on #2184: the phone rule's ID prefixes leave cards, addresses and phones around them alone.
  QTest::newRow("a phone beside an ID's prefix and tail is a phone")
   <<"Tel 555 S12-3456 | SO- 202673556 555-201-3344 | Tel 06.12.34 56.78 | SO- 202673556,555-201-3344 | 23456789 87654321 12.50"<<QStringList{"phone"}
   <<QStringList{"phone: 555 S12-3456","phone: 555-201-3344","phone: 06.12.34 56.78","phone: 202673556,555-201-3344","phone: 23456789","phone: 87654321 12.50"};
  QTest::newRow("three amounts side by side are no phone")<<"1234.56 5678.90 1234.56"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("amounts before a dotted pair are no phone")<<"889 2601.65 12.50 | 268.09 1869.96 12.50 | 1234.56 5678.90 12.50"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("an order label keeps an ID an ID")<<"Order No: S0-202624602 | Part Number: B673-4266 | Hotel: B673-4266 | Cancelled: S0-202624602"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a card before an amount gives no phone")<<"4242 4242 4242 4242 12.50"<<QStringList{"phone"}<<QStringList{};
  QTest::newRow("a card or address with a leading S or B misread is still found")<<"Paid S555-5555-5555-4444 ok | Server SB.51.100.7 up"<<QStringList{"card","ip"}<<QStringList{"card: S555-5555-5555-4444","ip: SB.51.100.7"};
  QTest::newRow("a German phone with a slash after its area code")<<"Tel. +49 30 / 813854 or 030 / 813854"<<QStringList{"phone"}<<QStringList{"phone: +49 30 / 813854","phone: 030 / 813854"};
  QTest::newRow("an EAN under its bar code is no phone")<<"EAN 9 602850 531546"<<all<<QStringList{};
  QTest::newRow("colour channels are no phone")<<"rgb 147 19 65"<<all<<QStringList{};
  QTest::newRow("a count with spaced thousands is no phone")<<"Visitors 1 912 615"<<all<<QStringList{};
  QTest::newRow("a Spanish mobile in threes is a phone")<<"Movil 612 345 678"<<all<<QStringList{"phone: 612 345 678"};
  QTest::newRow("a tracking number holds no phone")<<"Track 0018 6608 9920 8904 6465 17"<<all<<QStringList{};
  QTest::newRow("an expiry and CVC are no phone")<<"Expires 04 / 27 CVC 123"<<all<<QStringList{};
  QTest::newRow("an amount before its currency is no phone")<<"Total 1 234 567 €"<<all<<QStringList{};
  QTest::newRow("an amount after its currency is no phone")<<"Total £1 234 567"<<all<<QStringList{};
  // #1939 (group 13): 11-digit mobiles written whole.
  QTest::newRow("a Chinese mobile written whole")<<"Mobile 13812345678"<<all<<QStringList{"phone: 13812345678"};
  QTest::newRow("a UK mobile written whole")<<"Mobile 07700900123"<<all<<QStringList{"phone: 07700900123"};
  QTest::newRow("11 digits that are no mobile stay no phone")<<"Order 98765432101"<<all<<QStringList{};
  // #1939 (group 14): a CSV word shared by two fields leaves neither half bare.
  QTest::newRow("a phone after an address in a CSV row")<<"alice@example.com,+1 202 555 0143,Springfield"<<QStringList{"email","phone"}<<QStringList{"email: alice@example.com,+1","phone: 202 555 0143,Springfield"};
  QTest::newRow("a card after an address in a CSV row")<<"bob@example.com,4111 1111 1111 1111"<<QStringList{"email","card"}<<QStringList{"email: bob@example.com,4111","card: 1111 1111 1111"};
  // #3678: a card or phone joined to an email address by a bar, slash, comma or semicolon leaves neither half bare,
  // whether the number comes before or after the address.
  for(const auto& [name,bar]:std::initializer_list<std::pair<const char*,QString>>{
   {"pipe",QStringLiteral("|")},{"light table bar",QStringLiteral("\u2502")},{"heavy table bar",QStringLiteral("\u2503")},
   {"double table bar",QStringLiteral("\u2551")},{"broken bar",QStringLiteral("\u00A6")},{"fullwidth bar",QStringLiteral("\uFF5C")},
   {"slash",QStringLiteral("/")},{"comma",QStringLiteral(",")},{"semicolon",QStringLiteral(";")},
   {"misread right bracket",QStringLiteral("]")},{"misread left bracket",QStringLiteral("[")}}){
   QTest::newRow(qPrintable(QStringLiteral("card before an address joined by %1").arg(QLatin1String(name))))
    <<QString(QStringLiteral("4111 1111 1111 1111")+bar+QStringLiteral("alice@example.com"))<<QStringList{"email","card","phone"}
    <<QStringList{"card: 4111 1111 1111",QStringLiteral("email: 1111")+bar+QStringLiteral("alice@example.com")};
   QTest::newRow(qPrintable(QStringLiteral("card after an address joined by %1").arg(QLatin1String(name))))
    <<QString(QStringLiteral("alice@example.com")+bar+QStringLiteral("4111 1111 1111 1111"))<<QStringList{"email","card","phone"}
    <<QStringList{QStringLiteral("email: alice@example.com")+bar+QStringLiteral("4111"),"card: 1111 1111 1111"};
   QTest::newRow(qPrintable(QStringLiteral("phone after an address joined by %1").arg(QLatin1String(name))))
    <<QString(QStringLiteral("alice@example.com")+bar+QStringLiteral("202 555 0143"))<<QStringList{"email","card","phone"}
    <<QStringList{QStringLiteral("email: alice@example.com")+bar+QStringLiteral("202"),"phone: 555 0143"};
   QTest::newRow(qPrintable(QStringLiteral("phone before an address joined by %1").arg(QLatin1String(name))))
    <<QString(QStringLiteral("202 555 0143")+bar+QStringLiteral("alice@example.com"))<<QStringList{"email","card","phone"}
    <<QStringList{"phone: 202 555",QStringLiteral("email: 0143")+bar+QStringLiteral("alice@example.com")};
   QTest::newRow(qPrintable(QStringLiteral("international phone after an address joined by %1").arg(QLatin1String(name))))
    <<QString(QStringLiteral("alice@example.com")+bar+QStringLiteral("+1 202 555 0143"))<<QStringList{"email","card","phone"}
    <<QStringList{QStringLiteral("email: alice@example.com")+bar+QStringLiteral("+1"),"phone: 202 555 0143"};
   QTest::newRow(qPrintable(QStringLiteral("international phone before an address joined by %1").arg(QLatin1String(name))))
    <<QString(QStringLiteral("+1 202 555 0143")+bar+QStringLiteral("alice@example.com"))<<QStringList{"email","card","phone"}
    <<QStringList{"phone: +1 202 555",QStringLiteral("email: 0143")+bar+QStringLiteral("alice@example.com")};
  }
  QTest::newRow("card and phone between two bar-joined addresses")
   <<"alice@example.com|4111 1111 1111 1111|bob@example.com x | alice@example.com|+1 202 555 0143|bob@example.com"
   <<all
   <<QStringList{"email: alice@example.com|4111","card: 1111 1111","email: 1111|bob@example.com",
    "email: alice@example.com|+1","phone: 202 555","email: 0143|bob@example.com"};
  QTest::newRow("card after an address wrapped at its at sign")
   <<"alice@ | example.com|4111 1111 1111 1111"
   <<all
   <<QStringList{"email: alice@ example.com|4111","card: 1111 1111 1111"};
  QTest::newRow("card and IP joined to a phone by a bar")
   <<"4111 1111 1111 1111|202 555 0143 x | 202 555 0143|4111 1111 1111 1111 y | 192.0.2.10|202 555 0143 | 202 555 0143|192.0.2.10 z | 2001:db8::1/64|202 555 0143"
   <<all
   <<QStringList{"card: 4111 1111 1111 1111|202","phone: 555 0143","phone: 202 555","card: 0143|4111 1111 1111 1111",
    "ip: 192.0.2.10|202","phone: 555 0143","phone: 202 555","ip: 0143|192.0.2.10","ip: 2001:db8::1/64|202","phone: 555 0143"};
  QTest::newRow("phone before a CSV card word whose trailing field also wraps into a match")
   <<"The quick brown fox jumps over the lazy brown dog. | Another ordinary sentence fills the width cleanly. | +49(0)30 7819 3032,5357-8576-4818-7509,2026-022-22 | 12 done"
   <<all
   <<QStringList{"phone: +49(0)30 7819 12","card: 3032,5357-8576-4818-7509,2026-022-22"};
  // #3678 guards: dates, versions, order numbers, paths, prices, CIDRs and ports beside an address or bar stay readable.
  QTest::newRow("dates beside a bar- or slash-joined address stay readable")
   <<QStringLiteral("alice@example.com|2026-12-23 14-30-00 ok | 2026-12-23 14-30-00|alice@example.com | alice@example.com/2026-12-23 14:30 done | 2026/12/23 14-30-00\u2502alice@example.com")
   <<all
   <<QStringList{"email: alice@example.com|2026-12-23","email: 14-30-00|alice@example.com","email: alice@example.com/2026-12-23",QStringLiteral("email: 14-30-00\u2502alice@example.com")};
  QTest::newRow("versions beside a bar- or slash-joined address stay readable")
   <<"alice@example.com|67598 26.0909.7058 ok | 67598 26.0909.7058|alice@example.com | Version 2.11.7.54|alice@example.com note | alice@example.com/v2.11.7.54 2026"
   <<all
   <<QStringList{"email: alice@example.com|67598","email: 26.0909.7058|alice@example.com","email: 2.11.7.54|alice@example.com","email: alice@example.com/v2.11.7.54"};
  QTest::newRow("order numbers and SKUs beside a bar-joined address stay readable")
   <<"alice@example.com|Order #10234567 ok | Order #10234567|alice@example.com | SO- 202690544|alice@example.com note | B6 73-4266|alice@example.com | B6 73-4266]alice@example.com end | alice@example.com|B6 73-4266 done"
   <<all
   <<QStringList{"email: alice@example.com|Order","email: #10234567|alice@example.com","email: 202690544|alice@example.com","email: 73-4266|alice@example.com","email: 73-4266]alice@example.com","email: alice@example.com|B6"};
  QTest::newRow("paths, CIDRs and IP ports beside a bar or slash stay readable")
   <<"alice@example.com/users/2026 1234 ok | alice@example.com/2026/1234 5678 | alice@example.com|/var/log/2026-12-23 14:30 done | /var/log/2026-12-23 14-30-00|alice@example.com | 10.0.0.0/24 8080 443 ok | 2001:db8::1/64 8080 443 | host|192.168.10.20 200 done | host,192.168.10.20 200 | 10.0.0.1:8080 1234 ok | 2001:db8::123 456 7890 | [2001:db8::1]:8080 1234 done | [10.0.0.1]:8080 1234 | [alice@example.com]:2026 1234 ok"
   <<all
   <<QStringList{"email: alice@example.com/users/2026","email: alice@example.com/2026/1234","email: alice@example.com|/var/log/2026-12-23","email: 14-30-00|alice@example.com",
    "ip: 10.0.0.0/24","ip: 2001:db8::1/64","ip: host|192.168.10.20","ip: host,192.168.10.20","ip: 10.0.0.1:8080","ip: 2001:db8::123",
    "ip: [2001:db8::1]:8080","ip: [10.0.0.1]:8080","email: [alice@example.com]:2026"};
  QTest::newRow("prices beside a bar-joined address stay readable")
   <<"alice@example.com|$49.90 2026 ok | alice@example.com|446.41 16406.68 | 446.41 16406.68|alice@example.com done | alice@example.com|1 234 567 EUR | 1 234 567 EUR|alice@example.com ok"
   <<all
   <<QStringList{"email: alice@example.com|$49.90","email: alice@example.com|446.41","email: 16406.68|alice@example.com","email: alice@example.com|1","email: EUR|alice@example.com"};
  // #1939 (group 16): versions and section numbers shaped as addresses.
  QTest::newRow("a package version after an epoch is no address")<<"openssl 1:8.17.4.28-3.fc45"<<QStringList{"ip"}<<QStringList{};
  QTest::newRow("a package version before its release is no address")<<"libfoo 8.17.4.28-3.fc45"<<QStringList{"ip"}<<QStringList{};
  QTest::newRow("a section number is no address")<<"See Section 1.2.3.4 below"<<QStringList{"ip"}<<QStringList{};
  QTest::newRow("a version number is no address")<<"Version 2.11.7.54"<<QStringList{"ip"}<<QStringList{};
  QTest::newRow("a version requirement is no address")<<"gem 'rails', '>= 8.1.4.1' and pin ~> 10.2.0.4"<<QStringList{"ip"}<<QStringList{};
  QTest::newRow("an address range stays an address")<<"Pool 10.0.0.1-10.0.0.255"<<QStringList{"ip"}<<QStringList{"ip: 10.0.0.1-10.0.0.255"};
  QTest::newRow("an address split at a dot")<<"LISTEN 0 4096 148 .98.250.123:443 0.0.0.0:*"<<QStringList{"ip"}<<QStringList{"ip: 148 .98.250.123:443"};
  QTest::newRow("hex secret wrapped with a short tail")<<"SECRET = \"9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a | 08edc\""<<QStringList{"key"}<<QStringList{"key: SECRET = \"9f86d081884c7d659a2feaa0c55ad015a3bf4f1b2b0b822cd15d6c15b0f00a 08edc\""};
  // #1850, Kate on k72: a 64-character hex secret soft-wrapped so its last three letters and the
  // closing quote start the next line. The quote the first line left open closes there.
  const auto signing=QString("\"6311d6de7be2f57b64c74d411a0b3")+"7935201bc28fc32d62a927d6cfb5d343";
  QTest::newRow("hex secret wrapped with a letter-only tail")<<"SIGNING_HEX = | "+signing+" | edc\" | OWNER = \"ops\""<<QStringList{"key"}<<QStringList{"key: "+signing+" edc\""};
  QTest::newRow("hex secret wrapped with a letter-only tail and a comma")<<"KEYS = [ | "+signing+" | edc\", | ]"<<QStringList{"key"}<<QStringList{"key: "+signing+" edc\","};
  QTest::newRow("hex secret wrapped, its closing quote read curly")<<"SIGNING_HEX = | "+signing+" | edc\u201D | OWNER"<<QStringList{"key"}<<QStringList{"key: "+signing+" edc\u201D"};
  QTest::newRow("a tail closing a call stays with its token")<<"verify( | "+signing+" | edc\"); | done"<<QStringList{"key"}<<QStringList{"key: "+signing+" edc\");"};
  const auto signingSingle=QString("\u2018")+signing.mid(1);
  QTest::newRow("a tail closing a curly single quote")<<"KEY = | "+signingSingle+" | edc\u2019 | OWNER"<<QStringList{"key"}<<QStringList{"key: "+signingSingle+" edc\u2019"};
  QTest::newRow("a tail under a token with no open quote stays out")<<"SECRET "+signing.mid(1)+" | edc\" | later"<<QStringList{"key"}<<QStringList{"key: SECRET "+signing.mid(1)};
  QTest::newRow("a tail under a closed quote stays out")<<"SECRET "+signing+"\" | edc\" | later"<<QStringList{"key"}<<QStringList{"key: SECRET "+signing+"\""};
  QTest::newRow("a tail under a quote closed curly stays out")<<"SECRET "+signing+"\u201D | edc\" | later"<<QStringList{"key"}<<QStringList{"key: SECRET "+signing+"\u201D"};
  {// #1856: a token that ends its line takes no line below it that holds a card,
   // an address or a key of its own; each is its own match. Built in pieces for
   // the repository's secret scan.
   const auto token=QString("gh")+"p_"+"aB3dE5fG7hJ9kL1mN3pQ"+"5rS7tU9vW1xY3zA5";
   const auto hex=QString("\"6311d6de7be2f57b64c74d411a0b3")+"7935201bc28fc32d62a927d6cfb5d343";
   QTest::newRow("a token ending its line takes no card lines")<<"Bearer "+token+" | 4539 1488 0343 6467 | 4111 1111 1111 1111 | SIGNING_HEX = "+hex<<all
    <<QStringList{"key: "+token,"card: 4539 1488 0343 6467","card: 4111 1111 1111 1111","key: SIGNING_HEX = "+hex};
   QTest::newRow("a token ending its line takes no address line")<<"Bearer "+token+" | ops-alerts@example.com"<<all<<QStringList{"key: "+token,"email: ops-alerts@example.com"};
   const auto aws=QString("AKIA")+"IOSFODNN7EXAMPLE";
   QTest::newRow("a token ending its line takes no key line")<<"Bearer "+token+" | "+aws<<QStringList{"key"}<<QStringList{"key: "+token,"key: "+aws};
   const QString jwt=QString("e")+"yJhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9."+"e"+"yJzdWIiOiIxMjM0NTY3ODkwIiwibmFtZSI6IkV4YW1wbGUifQ."+"SflKxwRJSMeKKF2QT4fwpMeJf36POk6yJV_adQssw5c";
   const auto a=jwt.left(37),b=jwt.mid(37,47),c=jwt.mid(84);
   // Card lines read as one key still take the next line: its misread card (Luhn fails) stays covered.
   QTest::newRow("card lines read as a key keep a misread card below")<<"Card 4539 1488 0343 6467 Card 5425 2334 3010 9903 | Visa 4111 1171 1171 1171 MC 5555 5555 5555 4444"<<QStringList{"card","key"}
    <<QStringList{"key: Card 4539 1488 0343 6467 Card 5425 2334 3010 9903 Visa 4111 1171 1171 1171 MC 5555 5555 5555 4444"};
   QTest::newRow("JWT wrapped just after a dot")<<"id_token: "+a+" | "+b+" | "+c<<QStringList{"key"}<<QStringList{"key: "+a+" "+b+" "+c};
   // Sol on #1863: the dot lets a JWT's own next part through, not another key...
   QTest::newRow("a JWT part ending in a dot takes no key line")<<"id_token: "+a+" | "+aws<<QStringList{"key"}<<QStringList{"key: "+a,"key: "+aws};
   // ...a card earlier on the line leaves a wrapped JWT whole...
   QTest::newRow("a card before a wrapped JWT")<<"Card 4111 1111 1111 1111 id_token: "+a+" | "+b+" | "+c<<QStringList{"card","key"}<<QStringList{"key: 4111 1111 1111 1111 id_token: "+a+" "+b+" "+c};
   // Sol on #1957: a labelled card below a token stays a card line.
   QTest::newRow("a labelled card below a token is a card")<<"Bearer "+token+" | Visa 4110 4111 4112 4113"<<QStringList{"card","key"}<<QStringList{"key: "+token,"card: 4110 4111 4112 4113"};
   // ...a JWT has no length bound...
   QString payload;for(int i=0;i<12;++i)payload+=QString("e")+"yJzdWIiOiIxMjM0NTY3ODkwIiwibmFtZSI6IkV4YW1wbGUifQ";
   const QString big=jwt.left(37)+payload+"."+jwt.mid(88);
   QTest::newRow("a long JWT wrapped over four lines")<<"id_token: "+big.left(200)+" | "+big.mid(200,205)+" | "+big.mid(405,205)+" | "+big.mid(610)<<QStringList{"key"}<<QStringList{"key: "+big.left(200)+" "+big.mid(200,205)+" "+big.mid(405,205)+" "+big.mid(610)};
   // ...a hex run after a card on its line keeps its wrapped tail...
   QTest::newRow("a hex run after a card keeps its wrapped tail")<<"4111 1111 1111 1111 a3bf4f1b2b0b822cd15d6c15b0f00a9f86d081884c7d659a2feaa0c5 | 5ad015a3"<<QStringList{"card","key"}
    <<QStringList{"key: 4111 1111 1111 1111 a3bf4f1b2b0b822cd15d6c15b0f00a9f86d081884c7d659a2feaa0c5 5ad015a3"};
   QTest::newRow("a short hex run after a card keeps its wrapped tail")<<"4111 1111 1111 1111 a3bf4f1b2b0b822cd15d6c15b0f0 | 0a9f86d08188"<<QStringList{"card","key"}
    <<QStringList{"key: 4111 1111 1111 1111 a3bf4f1b2b0b822cd15d6c15b0f0 0a9f86d08188"};
   QTest::newRow("a quoted misread hex run after a card keeps its wrapped tail")<<QString("4111 1111 1111 1111 \u201Ca3bf4f1b2b0b822cd15d6cI5b0f0 | 0a9f86d08188\u201D")<<QStringList{"card","key"}
    <<QStringList{QString("key: 4111 1111 1111 1111 \u201Ca3bf4f1b2b0b822cd15d6cI5b0f0 0a9f86d08188\u201D")};
   QTest::newRow("a hex run in guillemets after a card keeps its wrapped tail")<<QString("4111 1111 1111 1111 \u00ABa3bf4f1b2b0b822cd15d6c15b0f0 | 0a9f86d08188\u00BB")<<QStringList{"card","key"}
    <<QStringList{QString("key: 4111 1111 1111 1111 \u00ABa3bf4f1b2b0b822cd15d6c15b0f0 0a9f86d08188\u00BB")};
   QTest::newRow("card lines read as a key take no number below them")<<"Card 4539 1488 0343 6467 Card 5425 2334 3010 9903 | 20261122"<<QStringList{"card","key"}
    <<QStringList{"key: Card 4539 1488 0343 6467 Card 5425 2334 3010 9903"};
   // ...and an address whose dot recognition lost is still an address.
   QTest::newRow("a token ending its line takes no address that lost its dot")<<"Bearer "+token+" | ops@EXAMPLE COM"<<all<<QStringList{"key: "+token,"email: ops@EXAMPLE COM"};}
  // m74 acceptance: a card cell right after an IPv4 cell, as recognition read a table row.
  // m74 xed: a string literal read with a straight and a curly quote before the key.
  QTest::newRow("AWS key after two quotes")<<QString("AWS_KEY = \"\u201CAKIAIOSFODNN7EXAMPLE\"")<<QStringList{"key"}<<QStringList{QString("key: AWS_KEY = \"\u201CAKIAIOSFODNN7EXAMPLE\"")};
  // Sol on #1826 (S20-S24).
  QTest::newRow("card after a No. label")<<"Ref No.4111 1111 1111 1111 ok"<<QStringList{"card"}<<QStringList{"card: No.4111 1111 1111 1111"};
  QTest::newRow("order IDs are not a card")<<"Order IDs: 120004 120005 120006 120007"<<QStringList{"card"}<<QStringList{};
  QTest::newRow("a quoted note after a key stays a word")<<QString("key AKIAIOSFODNN7EXAMPLE \u201Cnote\u201D")<<QStringList{"key"}<<QStringList{"key: AKIAIOSFODNN7EXAMPLE"};
  QTest::newRow("a quoted versioned slug is not a token")<<QString("see \u201Cglagent-installation-guide-v2\u201D")<<QStringList{"key"}<<QStringList{};
  {// Built in pieces: a long hex run beside a short label reads as a secret to the repository's scan.
   const QString digest=QString("9f86d081884c7d659a2feaa0c55ad015")+"a3bf4f1b2b0b822cd15d6c15b0f00a";
   QTest::newRow("a short word below a digest stays a word")<<digest+" | "+"I"+"D42"<<QStringList{"key"}<<QStringList{"key: "+digest};}
  QTest::newRow("card after an IPv4 address")<<"Ada 555.010.0123 198.51.100.7 5555-5555-5555-4444 renewal | Ben 203.0.113.9 3782-822463-10005 VIP"<<QStringList{"card"}<<QStringList{"card: 5555-5555-5555-4444","card: 3782-822463-10005"};
  QTest::newRow("IPv6 with a prefix length")<<"addr 2001:db8::8a2e:370:7334/64 up"<<all<<QStringList{"ip: 2001:db8::8a2e:370:7334/64"};
  QTest::newRow("a Luhn-failing card is not a phone")<<"Test 4111 1111 1111 1112 rejected"<<all<<QStringList{};
  QTest::newRow("a Luhn-failing Amex is not a phone")<<"Test 3782 822463 10006 rejected"<<all<<QStringList{};
  QTest::newRow("card with dashes and O confused")<<"Paid 5500-0000-0000-0OO4 ok"<<all<<QStringList{"card: 5500-0000-0000-0OO4"};
  QTest::newRow("Luhn invalid is no card")<<"Ref 4111 1111 1111 1112 x"<<QStringList{"card"}<<QStringList{};
  // Token shapes are put together here, so that no literal in the source looks
  // like a credential to a secret scanner. All of them are made up.
  const auto aws=QString("AK")+"IA"+"IOSFODNN7"+"EXAMPLE";
  const auto github=QString("gh")+"p_"+"aB3dE5fG7hJ9kL1mN3pQ"+"5rS7tU9vW1xY3zA5";
  const auto gitlab=QString("gl")+"pat-"+"xY7zA9bC1d"+"E3fG5hJ7kL";
  const auto slack=QString("xo")+"xb-"+"1234567890-"+"abcdefghij";
  const auto stripe=QString("sk")+"_li"+"ve_"+"4eC39HqLyjWD"+"arjtT1zdp7dc";
  const auto jwt=QString("ey")+"JhbGciOiJIUzI1NiJ9."+"ey"+"JzdWIiOiIxIn0."+"c2lnbmF0dXJlMTIz";
  const auto begin=QString("-----BEGIN ")+"PRIV"+"ATE KEY-----",end=QString("-----END ")+"PRIV"+"ATE KEY-----",body=QString("MIIEvQIBADAN")+"BgkqhkiG9w0BAQEFAASC";
  const auto hexRun=QString("9f86d081884c7d659a2feaa0c55ad015")+"a3bf4f1b2b0b822cd15d6c15b0f00a08";
  const auto base64Run=QString("dGhpc0lzQVNl")+"Y3JldEtleVZhbHVlMTIzNDU2Nzg5";
  QTest::newRow("AWS access key ID")<<"id = "+aws<<all<<QStringList{"key: "+aws};
  QTest::newRow("GitHub token")<<"value "+github<<all<<QStringList{"key: "+github};
  QTest::newRow("GitLab token")<<"use "+gitlab<<all<<QStringList{"key: "+gitlab};
  {const auto split=QString("g")+" Lpat-"+"sFemwPgF-3ZHngBqpURT";
   QTest::newRow("GitLab token read with its l as L, split after g")<<"4 GITLAB_TOKEN="+split<<all<<QStringList{"key: 4 GITLAB_TOKEN="+split};}
  // As recognition really returns them (#1428, the candidate pages measured on
  // fe838a950 and the realistic-token pages): long runs split into pieces with
  // misread characters, a separator lost or doubled, dashes read as other signs.
  const auto jwtPieces=QString("ey) hbGciOiJub25lin0. ")+"ey"+"jzdWliOijzeWS50aGVOaWwMtaW52YWxpZCJ}9. bm9OLWEtc2InbmF OdXj!";
  QTest::newRow("JWT split, its head and a brace misread")<<"Bearer "+jwtPieces<<all<<QStringList{"key: "+jwtPieces};
  const auto hexPieces=QString("024c56c5a7981f8")+" b29f289263d07 104 "+"457e2flccc84t490342a07aa"+" 75204e936";
  QTest::newRow("hex digest split, l and t misread")<<hexPieces<<all<<QStringList{"key: "+hexPieces};
  QTest::newRow("base64 split into five pieces")<<"c3ludGhid GijlG xvbmeg cnVulHNoY XBIIGZpeHR1cmU="<<all<<QStringList{"key: c3ludGhid GijlG xvbmeg cnVulHNoY XBIIGZpeHR1cmU="};
  const auto pemBegin=QString("--~-BEGIN ")+"PRIV"+"ATE KEY----",pemEnd=QString("-—--END ")+"PRIV"+"ATE KEY----";
  QTest::newRow("PEM block, dashes misread, body damaged")<<pemBegin+" | c3ludG hid GijlGludmFsaWwQga2V51G1hd | "+pemEnd<<all<<QStringList{"key: "+pemBegin+" c3ludG hid GijlGludmFsaWwQga2V51G1hd "+pemEnd};
  const auto githubLost=QString("ah")+"p a8Fq2LmZ0pQ7rS1tU3vW5xY7zA9bC1dE";
  QTest::newRow("GitHub token, g read as a and underscore lost")<<githubLost<<all<<QStringList{"key: "+githubLost};
  const auto gitlabSplit=QString("gl")+" pat- XLyKTIkTpZUib]6-4_AQ";
  QTest::newRow("GitLab token split, a bracket misread")<<gitlabSplit<<all<<QStringList{"key: "+gitlabSplit};
  const auto awsMisread=QString("AA")+"IA"+"ZEHSNS2XQPNJJIBK";
  QTest::newRow("AWS key ID, K read as A")<<"id "+awsMisread<<all<<QStringList{"key: "+awsMisread};
  const auto slackDoubled=QString("xO")+"Xxb-24096 7033545-243386374822-yl4Zv4tiJ8kaVNCEEOaAduls";
  const auto awsSmall=QString("AK")+"IA"+"wONYjZL6"+"MlIOVO4I";
  QTest::newRow("AWS key ID, capitals read as their small letters")<<awsSmall<<all<<QStringList{"key: "+awsSmall};
  QTest::newRow("Slack token, a letter doubled and split")<<slackDoubled<<all<<QStringList{"key: "+slackDoubled};
  // #2851: small light text on a dark page.
  const auto slackUpper=QString("XO")+"xb-"+"1234567890-"+"abcdefghij";
  QTest::newRow("Slack token, its first letter read as a capital")<<slackUpper<<all<<QStringList{"key: "+slackUpper};
  QTest::newRow("Slack token, its first letter read twice")<<"x"+slackUpper<<all<<QStringList{"key: x"+slackUpper};
  // #2851: how recognition reads small text on large pictures.
  QTest::newRow("a phone after a bullet read into it")<<"-020 7946 0958"<<all<<QStringList{"phone: -020 7946 0958"};
  QTest::newRow("a phone after a bullet, its last space lost")<<"-020 79460958"<<all<<QStringList{"phone: -020 79460958"};
  QTest::newRow("a negative amount is no phone after a bullet")<<"-1234567 -1 912 615 -12345678.90"<<all<<QStringList{};
  QTest::newRow("a label read into an IPv6 address")<<"Contact:2001:db8::42"<<all<<QStringList{"ip: Contact:2001:db8::42"};
  QTest::newRow("a double colon read as one")<<"to 2001:db8:42, now"<<all<<QStringList{"ip: 2001:db8:42,"};
  QTest::newRow("times and ratios are no address with a colon lost")<<"2026:12:30 16:10:5 2001:42 a::b"<<all<<QStringList{};
  QTest::newRow("IPv6 split at the double colon before a comma")<<"Peer 2001:db8: :42, up"<<all<<QStringList{"ip: 2001:db8: :42,"};
  QTest::newRow("IPv6 split at the double colon")<<"Peer 2001:db8: :42 up"<<all<<QStringList{"ip: 2001:db8: :42"};
  QTest::newRow("IPv6 with a dash read beside the double colon")<<"Route 2001:db8::-4? up"<<all<<QStringList{"ip: 2001:db8::-4?"};
  QTest::newRow("email with its last dot lost")<<"Write corpus@example invalid"<<all<<QStringList{"email: corpus@example invalid"};
  // #1942: any letter in a local part; no address in a systemd unit, an image name, a git remote,
  // a fediverse handle or a mail header's message ID; "|" read for the "l" before the "@";
  // an address recognition split at its "@" or before a domain dot.
  QTest::newRow("email with accented local parts")<<"josé_tanaka@tyrell.fr <zoë-jansen@oscorp.net>"<<all<<QStringList{"email: josé_tanaka@tyrell.fr","email: <zoë-jansen@oscorp.net>"};
  QTest::newRow("units, images, remotes and handles are no addresses")<<"user@1000.service getty@tty2.service Logo@2x.PNG icon@3x.png, git@github.com:org/repo.git follow @hana@mastodon.social"<<QStringList{"email"}<<QStringList{};
  // Sol on #1956: never a shorter domain inside one, and a path's first character may be a digit.
  QTest::newRow("no shorter domain inside a unit or a remote")<<"user@foo.bar.service git@source.example.com:org/repo.git git@github.com:1password/cli.git"<<QStringList{"email"}<<QStringList{};
  QTest::newRow("a real .target address and a word after a colon")<<"alice@mail.target alice@example.com:urgent"<<QStringList{"email"}<<QStringList{"email: alice@mail.target","email: alice@example.com:urgent"};
  QTest::newRow("a path unit and single-part remotes")<<"watch@home.path git@forge.example:repo.git git@forge.example:team+tools/repo.git"<<QStringList{"email"}<<QStringList{};
  QTest::newRow("an address ending a sentence before a number")<<"Mail jane@example.com. 2026 plans"<<QStringList{"email"}<<QStringList{"email: jane@example.com."};
  QTest::newRow("a header's colon read apart")<<"References : <CAF5x9q2@mail.gmail.com> | Message-ID: : <a1b2@mail.gmail.com>"<<QStringList{"email"}<<QStringList{};
  QTest::newRow("a domain label starting with a digit after a split dot")<<"jane@mx. 2fa.example.com"<<QStringList{"email"}<<QStringList{"email: jane@mx. 2fa.example.com"};
  QTest::newRow("a References word in prose")<<"References available from jane@example.com"<<QStringList{"email"}<<QStringList{"email: jane@example.com"};
  QTest::newRow("a message ID is no address")<<"Message-ID: <CAF5x9q2@mail.gmail.com> | In-Reply-To: <xyz@mail.example.com>"<<QStringList{"email"}<<QStringList{};
  QTest::newRow("an address on the next line of a header is one")<<"Message-ID: <CAF5x9q2@mail.gmail.com> | From: jane@example.com"<<QStringList{"email"}<<QStringList{"email: jane@example.com"};
  QTest::newRow("an address with a colon after it")<<"Mail jane@example.com: soon"<<QStringList{"email"}<<QStringList{"email: jane@example.com:"};
  QTest::newRow("an address before a port")<<"host jane@db.example.com:5432"<<QStringList{"email"}<<QStringList{"email: jane@db.example.com:5432"};
  QTest::newRow("l before the @ read as a bar")<<QString("Author: tanaka.|@mail.aperture.com jane+|@example.com jane\U00010400|@example.com")<<QStringList{"email"}<<QStringList{"email: tanaka.|@mail.aperture.com","email: jane+|@example.com",QString("email: jane\U00010400|@example.com")};
  QTest::newRow("an address split at its @ or a domain dot")<<"zoe.sato8 @wayne-corp.ai diego-reyes@ mail.fabrikam.com <kenji@gmail .com>"<<QStringList{"email"}<<QStringList{"email: zoe.sato8 @wayne-corp.ai","email: diego-reyes@ mail.fabrikam.com","email: <kenji@gmail .com>"};
  QTest::newRow("a split after punctuation or before a digit label")<<"<jane @example.com> jane+ @example.org jane@mx .2fa.example.com"<<QStringList{"email"}<<QStringList{"email: <jane @example.com>","email: jane+ @example.org","email: jane@mx .2fa.example.com"};
  QTest::newRow("a whole address takes no name after it")<<"alice@example.com .env"<<QStringList{"email"}<<QStringList{"email: alice@example.com"};
  QTest::newRow("a country code split from its domain")<<"alice@example.co .uk"<<QStringList{"email"}<<QStringList{"email: alice@example.co .uk"};
  // Sol on #1956: a key's next line read as "A91de @b3fa.aFe" still continues the key.
  {const QString hex=QStringLiteral("9f86d081884c7d65")+QStringLiteral("9a2feaa0c55ad015")+QStringLiteral("a3bf4f1b2b0b822c")+QStringLiteral("d15d6c15b0f0");
   QTest::newRow("a key's continuation is no split address")<<"secret: "+hex+" | A91de @b3fa.aFe"<<QStringList{"key"}<<QStringList{"key: secret: "+hex+" A91de @b3fa.aFe"};}
  // #1930: a chart legend's colour squares read as "@" beside amounts and model names are no addresses.
  QTest::newRow("legend swatches between amounts and names")<<"@ Opus 5.5 $8,520 @ Fable5.2 $5,535 @ Fable5.1 $590 @ Sonnet5.5 $325"<<all<<QStringList{};
  QTest::newRow("legend amount joined to the next swatch")<<"$5,535@Fable5.1 $590 535@Fable5.1 x@1.2 @ Sonnet5.5"<<all<<QStringList{};
  QTest::newRow("an address beside a legend still matches")<<"@ Opus 5.5 ops@example.com @ Fable5.2"<<all<<QStringList{"email: ops@example.com"};
  // On the final candidate (#1462) with the page cut into eight strips, the
  // 36-letter GitHub fixture at 14 px came back with its prefix gone.
  QTest::newRow("token collapsed into repeated letters, prefix lost")<<"oho aeaaaaaaeae aad ad aaa ae aa aaa aa aaaaaaaad"<<all<<QStringList{"key: aeaaaaaaeae aad ad aaa ae aa aaa aa aaaaaaaad"};
  // #1975: one character must be four in five of the run, not half: two or three letters mixed are what
  // recognition makes of drawn bars (a status page's uptime bars), so a token collapsed into two letters
  // is a limit now.
  QTest::newRow("token collapsed into two letters is a limit")<<"APC CCEEEECEEEECEEECEEEECEEECEEEECEEETT"<<all<<QStringList{};
  QTest::newRow("a status page's uptime bars are no key")<<"TEREEEREREEEREREERREREREREREREEREREREEERERERERRREREREREEREREREEERERREREEEREEEEROEOEEREEEOE"<<all<<QStringList{};
  QTest::newRow("uptime bars read as words are no key")<<"PULUUUUURU CURR RUC UULUUUUURUOUUURUR OU GURL RUGUUU UU URRUU RO CURURRRUREOUROURUURR"<<all<<QStringList{};
  QTest::newRow("npm's banner naming tokens in a sentence is no key")<<"npm tokens that bypass 2FA are being restricted — account changes (Aug 2026) and direct publishing (Jan 2027)."<<all<<QStringList{};
  {const QString body=QStringLiteral("a1B2c3D4e5").repeated(3)+QStringLiteral("F6g7H8");
   QTest::newRow("an npm token with its separator lost is still a key")<<QStringLiteral("np")+QStringLiteral("m ")+body<<all<<QStringList{QStringLiteral("key: np")+QStringLiteral("m ")+body};}
  QTest::newRow("prose naming a key beside a number is no setup key")<<"A blank key, or one longer than 255 characters, gets rejected"<<all<<QStringList{};
  QTest::newRow("an ornament of E and O is no hex")<<"EOOOOOOOOEOEOEOEOAEaEEaEEEOOOEOEOEOEOEOEOEOEOEOEOEOEOEOEOEOEOEOEOEEE"<<all<<QStringList{};
  QTest::newRow("a span of years is no phone")<<"© 1995-2026 eBay Inc. Douglas Adams (1952-2001)"<<all<<QStringList{};
  QTest::newRow("a Wikipedia temporary account is no phone")<<"(talk) ~2026-61798-25 edited Linux"<<all<<QStringList{};
  QTest::newRow("a phone beside a span of years still counts")<<"Since 1995-2026 call 212-555-0100"<<all<<QStringList{"phone: 212-555-0100"};
  QTest::newRow("a bearer token cut short beside a button is a key")<<"AAAAAAAAAAAAAAAAA… Regenerate"<<all<<QStringList{"key: AAAAAAAAAAAAAAAAA… Regenerate"};
  // Sol on #1976: the #1975 exemptions keep real secrets.
  QTest::newRow("an npm token with its separator, split into words, is a key")<<QStringLiteral("np")+QStringLiteral("m_ Ta By eza Faveru Bano fb37HkH5nE4T2s9c4p3")<<all<<QStringList{QStringLiteral("key: np")+QStringLiteral("m_ Ta By eza Faveru Bano fb37HkH5nE4T2s9c4p3")};
  QTest::newRow("hex with ones read as l is a key")<<"8delacell9be6fdaclbdllfldbbdeacle"<<all<<QStringList{"key: 8delacell9be6fdaclbdllfldbbdeacle"};
  QTest::newRow("an address in a filter's comparison is an address")<<"filter ip.addr == 192.168.0.1"<<all<<QStringList{"ip: 192.168.0.1"};
  QTest::newRow("an IPv6 address ending in :: is no loopback")<<"addr 0:0:1:: up"<<all<<QStringList{"ip: 0:0:1::"};
  QTest::newRow("a phone after a hash alone is a phone")<<"#2125550100"<<all<<QStringList{"phone: #2125550100"};
  QTest::newRow("a phone after Celular and a hash is a phone")<<"Celular: #912345678"<<all<<QStringList{"phone: #912345678"};
  QTest::newRow("a Korean service number is no span of years")<<"Phone: 1899-1995"<<all<<QStringList{"phone: 1899-1995"};
  QTest::newRow("a dialling form after a tilde is a phone")<<"Tel: ~+1-202-555-0143"<<all<<QStringList{"phone: ~+1-202-555-0143"};
  QTest::newRow("an address whose dot was lost before a mixed-case ending")<<"Write ops@example CoM"<<all<<QStringList{"email: ops@example CoM"};
  QTest::newRow("a phone after a hash and a bullet is a phone")<<"• #2125550100"<<all<<QStringList{"phone: #2125550100"};
  QTest::newRow("a run's number after a path and its dot is no phone")<<"go_modules in /. #1709579542 master"<<all<<QStringList{};
  QTest::newRow("an address whose dot was lost before live")<<"Write support@example live"<<all<<QStringList{"email: support@example live"};
  QTest::newRow("a page number after scan is no setup key")<<"scan pages 2345 from book"<<all<<QStringList{};
  QTest::newRow("a setup key in capitals with a group of digits")<<"Scan | JBSW 2345 EHPK XPAB"<<all<<QStringList{"key: JBSW 2345 EHPK XPAB"};
  QTest::newRow("a phone after a bracketed hash is a phone")<<"(#2125550100)"<<all<<QStringList{"phone: (#2125550100)"};
  QTest::newRow("a padded setup key with a group of digits")<<"Scan | jbsw 2345 hpkp xpab jbsw hpkp xpaa===="<<all<<QStringList{"key: jbsw 2345 hpkp xpab jbsw hpkp xpaa===="};
  QTest::newRow("a masked bearer token is no key")<<"AAAAAAAAAAAAAAAAAAAAAxxxxxxxxxxxxxxxxxxxx"<<all<<QStringList{};
  QTest::newRow("a bearer token's run of A's is a key")<<"AAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"<<all<<QStringList{"key: AAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"};
  QTest::newRow("a UUID split before its last group is no phone")<<"UUID 550e8400-e29b-41d4-a7 16-446655440000 assigned to device VM-07."<<all<<QStringList{};
  // Ordinary lines that resembled tokens or numbers once words were joined.
  QTest::newRow("a version is not a phone")<<"Release 26.1112.4660 for Ubuntu 24.04"<<all<<QStringList{};
  QTest::newRow("capitalized words with numbers are no token")<<"Scores: Team Alpha 3, Team Bravo 2, Team Charlie 0 after 90 minutes"<<all<<QStringList{};
  QTest::newRow("a hardware line is no token")<<"MacBookPro16,1 Intel Core i7-9750H 2.6GHz 6-Core 32GB DDR4 2666MHz"<<all<<QStringList{};
  QTest::newRow("a prefix inside a word is no token")<<"ghosts haunt the lighthouse and they Included 24 photos of 2026 for everyone"<<all<<QStringList{};
  // #1839: a token at its usual length ends there; the ordinary words after
  // it are left out, read whole, split or with a letter doubled, as putgd-ocr
  // read the line in Liberation Serif 14 px, Adwaita Sans 32 px and Liberation
  // Sans 32 px. A token read short keeps a word after it in its usual length.
  QTest::newRow("words after a whole token")<<"Your token "+github+" was leaked today"<<QStringList{"key"}<<QStringList{"key: "+github};
  const auto githubThree=QString("gh")+"p_aB3dESfG7hJ9kL"+" 1mN3pQ5rS7tU9vW"+" 1xY3zA5";
  QTest::newRow("words after a token read in three pieces")<<"Your token "+githubThree+" leaked today"<<QStringList{"key"}<<QStringList{"key: "+githubThree};
  const auto githubTail=QString("gh")+"p_aB3dE5fG7hJ9kLIMN3pQ5rS7tU9VW1xY"+" 3ZA5";
  QTest::newRow("words after a token whose tail is a word")<<"Your token "+githubTail+" leaked today"<<QStringList{"key"}<<QStringList{"key: "+githubTail};
  const auto githubLong=QString("gh")+"p_aB3dE5fG"+" 7hJ9kLImMN3pQ5rS7tU9VW1xY3ZA5";
  QTest::newRow("words after a token read a letter long")<<"Your token "+githubLong+" leaked today"<<QStringList{"key"}<<QStringList{"key: "+githubLong};
  const auto githubShort=QString("gh")+"p_aB3dESfG7h9kLImN3pQ5rS7tUSwW"+" 1xY3zA5";
  const auto githubLabel=QString("GITHUB_TOKEN=gh")+"p_aB3dE5fG7hJ9kL1mN3pQ5rS7tU9vW";
  QTest::newRow("a token after a label in its word, its tail split off")<<githubLabel+" xyzabcd was leaked today"<<QStringList{"key"}<<QStringList{"key: "+githubLabel+" xyzabcd"};
  // Sol on #1839: a doubled character leaves the token's last letter or two as a piece of its own
  // just past its length; a JWT has no one length; a rejected "gho" in a URL hides no real prefix.
  const auto githubDoubled=QString("gh")+"p_aB3dE5fG7hJ9kL1mN3pQ5rS7tU9vW1xY3zAA";
  QTest::newRow("a doubled character leaves a last letter past the length")<<"Your token "+githubDoubled+" q was leaked today"<<QStringList{"key"}<<QStringList{"key: "+githubDoubled+" q"};
  QTest::newRow("a doubled character leaves two last letters past the length")<<"Your token "+githubDoubled+" qz was leaked today"<<QStringList{"key"}<<QStringList{"key: "+githubDoubled+" qz"};
  QString jwtLong=QString("ey")+"JhbGciOiJIUzI1NiJ9.";for(int i=0;i<18;++i)jwtLong+=QString("ey")+"JzdWIiOiIxMjM0NTY3ODkwIn0";jwtLong+=QString(".c2lnbmF0dXJl")+"MTIzNDU2Nzg5MA";
  QTest::newRow("a long JWT keeps its last lowercase piece")<<"Bearer "+jwtLong+" abc"<<QStringList{"key"}<<QStringList{"key: "+jwtLong+" abc"};
  QTest::newRow("a token after a URL path with a gho word")<<"see https://example.test/ghost/settingsconfiguration/"+github<<QStringList{"key"}<<QStringList{"key: https://example.test/ghost/settingsconfiguration/"+github};
  QTest::newRow("a token read short keeps the next word")<<"Your token "+githubShort+" was leaked today"<<QStringList{"key"}<<QStringList{"key: "+githubShort+" was"};
  const auto githubSlash=QString("gh")+"p_aB3dESfG7h/9kLImN3pQ5rS7tU9vW1x"+"\u00a53zA5";
  QTest::newRow("words after a token with J read as a slash")<<"Your token "+githubSlash+" was leaked today"<<QStringList{"key"}<<QStringList{"key: "+githubSlash};
  QTest::newRow("Slack token")<<"chat "+slack+" here"<<all<<QStringList{"key: "+slack+" here"};
  QTest::newRow("Stripe key")<<stripe+" set"<<all<<QStringList{"key: "+stripe+" set"};
  QTest::newRow("JWT")<<"Bearer "+jwt<<all<<QStringList{"key: "+jwt};
  // #1875: a stray character read joined before an unlabelled token's eyJ is covered with it.
  for(const auto stray:{QString("l"),QString("I"),QString("|"),QString("1"),QString("J"),QString("j"),QString("["),QString("{")})
   QTest::newRow(qPrintable("unlabelled JWT read with a stray "+stray))<<"$ echo "+stray+jwt<<all<<QStringList{"key: "+stray+jwt};
  // As putgd-ocr read xed's caret and an unlabelled JWT over three rows on m74 (PR #1863's acceptance).
  const auto caretRead=QString("l")+"eyJhbGci0iJIUZIINiIsInR5cCI6IkpXVCI9. "+"ey"+"JzdWIi0iIxXMjMONTY30Dkwliw- | ibmFtZSI6IkpvaG4gRG9LIiwiaWFOI "
   +"joxNTE2MjM5MDIyfQ.SfLKxwRISMeKKF2Q- | T4fwpMeJ f36POk6yJV_adQssw5c";
  QTest::newRow("unlabelled JWT behind an editor's caret, over three rows")<<caretRead<<all<<QStringList{"key: "+QString(caretRead).remove("| ")};
  // The caret and the header's J both misread: the payload's eyJ after the dot finds the token.
  const auto headerMisread=QString("|eyf")+"hbGciOiJIUzI1NiJ9."+"ey"+"JzdWIiOiIxIn0."+"c2lnbmF0dXJlMTIz";
  QTest::newRow("unlabelled JWT whose header is misread")<<"Seen "+headerMisread<<all<<QStringList{"key: "+headerMisread};
  for(const auto head:{QString("ey"),QString("ley"),QString("Jey")}){
   const auto split=head+" JhbGciOiJIUzI1NiJ9."+"ey"+"JzdWIiOiIxIn0."+"c2lnbmF0dXJlMTIz";
   QTest::newRow(qPrintable("a JWT head read as a word of its own: "+head))<<"Seen "+split<<all<<QStringList{"key: "+split};
  }
  const auto jewSplit=QString("Jew hbGciOiJIUzI1NiJ9.")+"ey"+"JzdWIiOiIxIn0."+"c2lnbmF0dXJlMTIz";
  const auto headTwoWords=QString("ley JhbGci0i JSUZI1NiIsInR5cCI6IkpXVCJ9.")+"ey"+"IzdWIiOiIxIn0."+"c2lnbmF0dXJlMTIz";
  QTest::newRow("a JWT head split over two words, the payload's J misread")<<"Seen "+headTwoWords<<all<<QStringList{"key: "+headTwoWords};
  QTest::newRow("a JWT head read with its y and J misread")<<"Seen "+jewSplit<<all<<QStringList{"key: "+jewSplit};
  // As putgd-ocr read the caret merged with the e: in a Firefox text field on m74 and k72, and in Kate on k72.
  const auto browserField=QString("k")+"yJhbGci0iJSUZI1INiIsInR5cCI6IkpXVCIsImtpZC1I6ImxhYiO3In0."+"ey | "
   +"JzdW1i0iJzdmMtcmVwb3JOcyIsImF1ZC16ImFwaSIsImV4cCI6MTcSNTAW | MDAWMHO . s8wEdbt4pQJ gmIWOmIms9mbTEGLVEOMDMU7KMdNucvI";
  QTest::newRow("a JWT behind a text field's caret read as kyJ")<<browserField<<all<<QStringList{"key: "+QString(browserField).remove("| ")};
  const auto kateRead=QString("b")+"yJhbGc iOiJIUZIANiIsInR5cCI6IkpXVCI9. "+"ey"+"JzdWIiOiIxMjMONTY30Dkw | TiwibmFtZSI6IkpvaG4gRG9LIiwiawFOI j oxNTE2MjJM5MDIyfQ.Sf LKxwRJISM";
  QTest::newRow("a JWT behind an editor's caret read as byJ")<<kateRead<<all<<QStringList{"key: "+QString(kateRead).remove("| ")};
  // Sol on #1883: a JWT wrapped inside its header keeps its continuation, the first fragment
  // there included; a head split over short words or merged into "ky" is covered; a dotted
  // name or prose with a date is no JWT; a whole JWT takes no short word before it.
  const auto wrapHead=QString("ey")+"JhbGciOiJSUzI1NiIsInR5cCI6IkpXVCIsImtpZCI6Imxh | Nkl YWItMDci9."+"ey"+"JzdWIiOiIxIn0.c2lnbmF0";
  QTest::newRow("a JWT wrapped inside its header keeps its next line")<<"token: "+wrapHead<<all<<QStringList{"key: "+QString(wrapHead).remove("| ")};
  const auto headThree=QString("ley Jhb GciOiJIUzI1NiJ9.")+"ey"+"JzdWIiOiIxIn0."+"c2lnbmF0dXJlMTIz";
  QTest::newRow("a JWT head split over three words")<<"Seen "+headThree<<all<<QStringList{"key: "+headThree};
  const auto kySplit=QString("ky JhbGciOiJIUzI1NiJ9.")+"ey"+"JzdWIiOiIxIn0."+"c2lnbmF0dXJlMTIz";
  QTest::newRow("a caret merged into ky and split off")<<"Seen "+kySplit<<all<<QStringList{"key: "+kySplit};
  QTest::newRow("a dotted name is no JWT payload")<<"see archive.eyJanuary2026.ReleaseNotes.pdf today"<<all<<QStringList{};
  QTest::newRow("prose with a date after a stray-read prefix is no JWT")<<"leyJanuary 2026. Release notes for the new version"<<all<<QStringList{};
  QTest::newRow("a whole JWT takes no short word before it")<<"Seen ley "+jwt<<all<<QStringList{"key: "+jwt};
  const auto parenHead=QString("ley) hbGciOiJIUzI1NiJ9.")+"ey"+"JzdWIiOiIxIn0."+"c2lnbmF0dXJlMTIz";
  QTest::newRow("a JWT head split off with its J read as a parenthesis")<<"Seen "+parenHead<<all<<QStringList{"key: "+parenHead};
  QTest::newRow("a word before a JWT whose head is in its own word stays out")<<"See eyewear "+headerMisread<<all<<QStringList{"key: "+headerMisread};
  QTest::newRow("a whole JWT does not take a second one on the next line")<<"Seen "+jwt+" | Seen "+headerMisread<<all<<QStringList{"key: "+jwt,"key: "+headerMisread};
  QTest::newRow("a whole JWT ending in a comma does not take one on the next line")<<"Seen "+jwt+", | Seen "+headerMisread<<all<<QStringList{"key: "+jwt+",","key: "+headerMisread};
  {const auto header=QString("ey")+"JhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.",rest=QString("ey")+"JzdWIiOiIxIn0.c2lnbmF0dXJlMTIz";
   QTest::newRow("a JWT after a dotted label wrapped after its first dot")<<"auth.session.jwt="+header+" | "+rest<<all<<QStringList{"key: auth.session.jwt="+header+" "+rest};}
  QTest::newRow("a stray character before eyJ in plain words stays out")<<"ley January, Jey June, |eyJuly and 1eyJacket sizes"<<all<<QStringList{};
  QTest::newRow("words around a stray-read JWT prefix stay out")<<"the ley lines, they said, run under leyden jars and eyJanuary"<<all<<QStringList{};
  QTest::newRow("PEM private key block")<<begin+" | "+body+" | Zm9vYmFy "+end+" done"<<all<<QStringList{"key: "+begin+" "+body+" Zm9vYmFy "+end+" done"};
  // #1894: developer secrets with no prefix of their own, and more providers' prefixes. Every value is
  // made up and put together from parts.
  {const auto pg=QString("postgres://app_user:")+"o6!y*G3Sgq"+"jRr8#AzU@10.32.190.22:5432/prod";
   QTest::newRow("a connection string with a password")<<"url "+pg<<all<<QStringList{"key: "+pg};
   QTest::newRow("a connection string split by recognition")<<"postgres://app_user :06! y*G3Sgq"+QString("jRr8#AzU@10.32.190.22:5432/prod")<<all<<QStringList{"key: postgres://app_user :06! y*G3Sgq"+QString("jRr8#AzU@10.32.190.22:5432/prod")};
   const auto mongo=QString("mongodb+srv: //admin: bgE40V20UD6 LDHj 2c Luster®.z6ohj .mongodb.net/?retrywrites=true");
   QTest::newRow("a connection string whose @ was lost")<<mongo<<all<<QStringList{"key: "+mongo};
   const auto redis=QString("redis://:Kx82mPq0")+"LzR7@cache.internal:6379/0";
   QTest::newRow("a connection string with a password and no user")<<redis<<all<<QStringList{"key: "+redis};
   QTest::newRow("a URL after a variable's name")<<"DATABASE_URL="+pg<<all<<QStringList{"key: DATABASE_URL="+pg};}
  QTest::newRow("URLs with a port and no password stay visible")<<"http://localhost:3000/api ssh://git@github.com:22/x postgres://localhost/db https://example.com:8443"<<QStringList{"key"}<<QStringList{};
  QTest::newRow("a connection string with a reference stays visible")<<"postgres://app:${DB_PASSWORD}@db/prod"<<all<<QStringList{};
  // #1965: a password may hold an @ itself; the last @ before the host ends it. An address and a path's @ are no password.
  {const auto at=QString("postgres://app:p@ss!w0")+"rd@db.internal:5432/app";
   QTest::newRow("a connection string whose password holds an @")<<at<<all<<QStringList{"key: "+at};
   const auto two=QString("DATABASE_URL=mysql://root:Kx9@mQ")+"2z@10.0.0.5/app";
   QTest::newRow("a connection string whose password starts with a short piece before an @")<<two<<all<<QStringList{"key: "+two};
   // ...judged on the password alone, in its own word, in one pass (Sol on #1967).
   const auto query=QString("https://app:Q7v")+"9r@db.test?display=XXXXXX&contact=a@b.test";
   QTest::newRow("a query's masked value does not hide the password")<<query<<QStringList{"key"}<<QStringList{"key: "+query};
   QString many=QString("https://app:Q7v")+"9r@db.test?q=";for(int i=0;i<16000;++i)many+=QStringLiteral("a@");
   QTest::newRow("a long query full of @ keeps the password covered")<<many<<QStringList{"key"}<<QStringList{"key: "+many};
   const auto lead=QString("postgres://app:@c9")+"v2@db.test/app";
   QTest::newRow("a password that starts with an @")<<lead<<QStringList{"key"}<<QStringList{"key: "+lead};
   QTest::newRow("a user with an empty password and its host")<<"postgres://app:@db.test/app"<<QStringList{"key"}<<QStringList{};
   QTest::newRow("an address later in the sentence makes no password")<<"See https://app:example@host for alice@example.com"<<QStringList{"key"}<<QStringList{};
   QTest::newRow("an address and a URL with an @ in its path are no password")<<"mail alice@example.com or see https://example.com:8443/a@b and ssh://git@github.com:22/x"<<QStringList{"key"}<<QStringList{};}
  QTest::newRow("a secret-named value in a word")<<"DB_PASSWORD="+QString("Tr0ub4dor")+"&3xyz!Q"<<all<<QStringList{"key: DB_PASSWORD="+QString("Tr0ub4dor")+"&3xyz!Q"};
  QTest::newRow("a secret-named value after its name")<<"password: "+QString("Hn4!vQ8z")+"R2#wLp"<<all<<QStringList{"key: "+QString("Hn4!vQ8z")+"R2#wLp"};
  QTest::newRow("a quoted value in JSON")<<"\"client_secret\": \""+QString("q9Lm2Vx7")+"Tz4Rb8Nc\","<<all<<QStringList{"key: \""+QString("q9Lm2Vx7")+"Tz4Rb8Nc\","};
  QTest::newRow("a name and value around a lone equals sign")<<"API_KEY = "+QString("q9Lm2Vx7")+"Tz4Rb8Nc"<<all<<QStringList{"key: "+QString("q9Lm2Vx7")+"Tz4Rb8Nc"};
  QTest::newRow("basic credentials after Authorization")<<"Authorization: Basic "+QString("dXNlcjpw")+"YXNz"<<all<<QStringList{"key: "+QString("dXNlcjpw")+"YXNz"};
  {const auto hf=QString("h")+"f_"+"g5EeE5B7YX3uvHNiAwxFEk"+"oni8gX0280Yi";
   const auto line=QString("{\"ts\":\"2026-03-03T14:31:31.651Z\",\"level\":\"info\",\"HUB_TOKEN\":\"")+"q9Lm2Vx7Tz"+"4Rb8Nc1Kp6\"}";
   QTest::newRow("a secret-named value inside a JSON log line")<<line<<all<<QStringList{"key: "+line};
   QTest::newRow("a Hugging Face token with digits")<<"token "+hf<<all<<QStringList{"key: "+hf};
   QTest::newRow("a CSV row of name and value")<<"SESSION_SECRET,"+QString("q9Lm2Vx7Tz")+"4Rb8Nc1Kp6,diego"<<all<<QStringList{"key: SESSION_SECRET,"+QString("q9Lm2Vx7Tz")+"4Rb8Nc1Kp6,diego"};
   QTest::newRow("a Laravel app key")<<"APP_KEY=base64:"+QString("eIwf0hlV/SnhB94o69WQ")+"EVPBCenpTKzLUJHUNmtrnxA="<<all<<QStringList{"key: APP_KEY=base64:"+QString("eIwf0hlV/SnhB94o69WQ")+"EVPBCenpTKzLUJHUNmtrnxA="};
   QTest::newRow("a public value under a token's name stays visible")<<"NEXT_PUBLIC_MAPBOX_TOKEN="+QString("pk")+".eyJ1IjoiLuHcBDPMWxGwuC521h"<<QStringList{"key"}<<QStringList{};}
  QTest::newRow("a sentence after a secret's name stays visible")<<"Password: must be at least 8 characters"<<all<<QStringList{};
  QTest::newRow("settings about a secret stay visible")<<"LOG_LEVEL=debug PORT=8080 TOKEN_TTL=3600 PASSWORD_MIN_LENGTH=12 AUTH_ENABLED=true PWD=/home/lab"<<all<<QStringList{};
  QTest::newRow("a secret's reference or placeholder stays visible")<<"DB_PASSWORD=${DB_PASSWORD} | API_KEY=<your-key> | SECRET_KEY=changeme | token: "+QString(12,'*')<<all<<QStringList{};
  QTest::newRow("references, placeholders and addresses under a secret's name stay visible")<<"password = process.env.STRIPE_SECRET_KEY | config.token = 'os.environ[\"API_KEY\"]' | token = \"YOUR_TOKEN_HERE\" | export OPENAI_API_KEY=your-api-key-here | \"password\": \"op://Prod/Stripe/credential\" | export token=redis://localhost:6379/0 | token='gh"+QString("p_t37p9f'")<<all<<QStringList{};
  {const auto publishable=QString("pk")+"_live_"+"51VEWWvHWLlOupEdQRNvTZ07KS22Md1OXbXWv5bVFQII5SBGHsW3TbeJfMB5bHr2b";
   const auto ssh=QString("ssh-ed25519 ")+"AAAAC3NzaC1lZDI1NTE5AAAA"+"IMFh+rSm1njPFDmeeN0SmccpgHSVGnjCMHgYrnNgpDrh mei@laptop";
   const auto cert=QString("-----BEGIN CERTIFICATE----- | ")+"MIIDdzCCAl+gAwIBAgIEAgAAuTANBgkqhkiG9w0BAQUFADBaMQswCQYDVQQGEwJJ | -----END CERTIFICATE-----";
   QTest::newRow("a publishable key stays visible")<<"STRIPE_PUBLISHABLE_KEY="+publishable<<QStringList{"key"}<<QStringList{};
   QTest::newRow("an SSH public key stays visible")<<ssh<<QStringList{"key"}<<QStringList{};
   QTest::newRow("a certificate stays visible")<<cert<<QStringList{"key"}<<QStringList{};
   QTest::newRow("a data URI stays visible")<<"logo data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAADhewiA+uumqndKMBzpqOlp0iuvjFtxLSzdO3JL"<<QStringList{"key"}<<QStringList{};}
  QTest::newRow("ordinary config stays visible")<<"host: localhost port: 5432 user: app_user"<<all<<QStringList{};
  {const auto slack=QString("https://hooks.slack.com/services/")+"TZSAMVP0C/BG3X3JY75/"+"B5bIUbqVUVxFD1Os2MNmZXOA";
   const auto misread=QString("https://hooks.slLack.com/services/")+"TZSAMVPOC/BG3X3JY75/"+"B5bIUDQVUVXFD10s2MNMZXOA";
   const auto discord=QString("https://discord.com/api/webhooks/")+"1187362049118123456/"+"Zq8Lm2Vx7Tz4Rb8Nc1Kp6Wd3Hs5Jg0Fy";
   QTest::newRow("a Slack webhook")<<"hook "+slack<<all<<QStringList{"key: "+slack};
   QTest::newRow("a Slack webhook as recognition misreads it")<<misread<<all<<QStringList{"key: "+misread};
   QTest::newRow("a Discord webhook")<<"# Discord: "+discord<<all<<QStringList{"key: "+discord};
   QTest::newRow("a Slack page that is no webhook stays visible")<<"https://api.slack.com/apps https://hooks.slack.com/"<<all<<QStringList{};}
  {const auto openai=QString("sk-")+"proj-"+"Vq7Zr2Lp9XkT4mWbT3Bl"+"bkFJn8Yc5Rd1Hs6Qe3Ug";
   const auto anthropic=QString("sk-")+"ant-api03-"+"cw6rFL9ges3oH4nsYPqw"+"uf75KZuFk6ZvBsNH-ggw";
   const auto google=QString("AI")+"za"+"2XIThrWWmz_SKMCC_ZsP"+"r3kk-HGDl9_ykQY";
   const auto npm=QString("np")+"m_"+"GbdijE3mhEah5i8WSEqty"+"Q7boviOYApBTro7";
   const auto hf=QString("h")+"f_"+"FBWMJXMsTboQsSZOBrA"+"xzNjqLmWpKrTs";
   const auto sendgrid=QString("S")+"G."+"vtP4VGTvg-q_NZDzD8ANfn."+"CJiRpIZuptzIZxIryKyh9ZOkDtq57uMVk4Jp8d3HZGn";
   const auto ocean=QString("do")+"p_v1_"+"d88268ac6371c4bc2e05f571e4c11a98"+"c13bea97aee322da81676ac7047c5f0d";
   const auto shopify=QString("sh")+"pat_"+"e33b58c5264392f6"+"d0492555b8ad9c1e";
   const auto twilio=QString("S")+"K"+"b692cc1a230bd2f8"+"57b7d5b2d55685a1";
   const auto mailgun=QString("ke")+"y-"+"7896b99d719f5a08"+"c8b0d388fced1bb0";
   QTest::newRow("an OpenAI key")<<"OPENAI_API_KEY="+openai<<all<<QStringList{"key: OPENAI_API_KEY="+openai};
   QTest::newRow("an Anthropic key")<<"key "+anthropic<<all<<QStringList{"key: "+anthropic};
   QTest::newRow("a Google API key")<<"key "+google<<all<<QStringList{"key: "+google};
   QTest::newRow("an npm token")<<"token "+npm<<all<<QStringList{"key: "+npm};
   QTest::newRow("a Hugging Face token")<<"token "+hf<<all<<QStringList{"key: "+hf};
   QTest::newRow("a SendGrid key split after SG.")<<"SENDGRID_KEY=S"+QString("G. ")+sendgrid.mid(3)<<all<<QStringList{"key: SENDGRID_KEY=S"+QString("G. ")+sendgrid.mid(3)};
   QTest::newRow("a DigitalOcean token after its name")<<"DO_TOKEN="+ocean<<all<<QStringList{"key: DO_TOKEN="+ocean};
   QTest::newRow("a Shopify token")<<"token "+shopify<<all<<QStringList{"key: "+shopify};
   QTest::newRow("a Twilio key")<<"sid "+twilio<<all<<QStringList{"key: "+twilio};
   QTest::newRow("a Mailgun key")<<"mail "+mailgun<<all<<QStringList{"key: "+mailgun};
   QTest::newRow("words that start like a prefix stay visible")<<"TASK SKU-1234 key-value hfold npmrc AIzone SG.config"<<all<<QStringList{};}
  {const auto begin=QString("-----BEGIN RSA ")+"PRIV"+"ATE KEY-----",end=QString("-----END RSA ")+"PRIV"+"ATE KEY-----";
   const auto damaged=QString("MITEOWIBAAKCAQEAHr€Lx")+"O6iBCd5V$NA LeO1 Lp§Mw";
   QTest::newRow("a PEM block takes a damaged first body line")<<begin+" | "+damaged+" | q7XbSLr2Vt4kKps8NmiZc6wd3Hs5JgoFy | "+end<<all<<QStringList{"key: "+begin+" "+damaged+" q7XbSLr2Vt4kKps8NmiZc6wd3Hs5JgoFy "+end};}
  // Sol on #1903.
  {const QStringList urls{QString("postgres://app:%40Ri")+"dge7@db/prod",QString("redis://:82")+"9413@db/0",QString("postgres://alice:Hi")+"ll:8x@db/prod"};
   for(const auto& url:urls)QTest::newRow(qPrintable("a connection string's password: "+url.left(10)))<<"url "+url<<QStringList{"key"}<<QStringList{"key: "+url};}
  QTest::newRow("a port at the end of a word is no password")<<"http://localhost:3000 ready"<<QStringList{"key"}<<QStringList{};
  QTest::newRow("a numeric password")<<"PASSWORD="+QString("82")+"9413"<<QStringList{"key"}<<QStringList{"key: PASSWORD="+QString("82")+"9413"};
  QTest::newRow("a value with a filler word inside")<<"SESSION_SECRET=H7-ex"+QString("ample-r9F4")<<QStringList{"key"}<<QStringList{"key: SESSION_SECRET=H7-ex"+QString("ample-r9F4")};
  QTest::newRow("a password of symbols in one word")<<"PASSWORD='R!$^"+QString("&*()#'")<<QStringList{"key"}<<QStringList{"key: PASSWORD='R!$^"+QString("&*()#'")};
  {const auto aws=QString("AK")+"IA"+"QXXXXZ7TBNV2XK4L";QTest::newRow("an AWS key with four X in it")<<"id "+aws<<QStringList{"key"}<<QStringList{"key: "+aws};}
  QTest::newRow("acronym names")<<"APIKey="+QString("q9Lm2Vx7")+"Tz4Rb8Nc | DBPassword: Hn4!"+QString("vQ8zR2#wLp")<<QStringList{"key"}<<QStringList{"key: APIKey="+QString("q9Lm2Vx7")+"Tz4Rb8Nc","key: Hn4!"+QString("vQ8zR2#wLp")};
  QTest::newRow("a public-named password")<<"PUBLIC_DB_PASSWORD="+QString("Tr0ub4dor")+"&3xyz!Q"<<QStringList{"key"}<<QStringList{"key: PUBLIC_DB_PASSWORD="+QString("Tr0ub4dor")+"&3xyz!Q"};
  {const auto cert=QString("-----BEGIN CERTIFICATE-----"),priv=QString("-----BEGIN RSA PRIV")+"ATE KEY-----",privEnd=QString("-----END RSA PRIV")+"ATE KEY-----";
   const auto body=QString("MIIEowIBAAKCAQEAHrLx06iBCd5V")+"NAle01lpMwSBDLe";
   QTest::newRow("a private key after a certificate missing its END")<<cert+" | MIIDdzCCAl+gAwIBAgIEAgAAuTAN | "+priv+" | "+body+" | "+privEnd+" | -----END PUBLIC KEY-----"<<QStringList{"key"}<<QStringList{"key: "+priv+" "+body+" "+privEnd};}
  {const auto grafana=QString("bt")+"Zq8Lm2Vx7Tz4Rb8Nc1Kp6Wd3Hs5Jg0Fy";
   QTest::newRow("a Grafana token split after glc")<<"token gl"+QString("c ")+grafana<<QStringList{"key"}<<QStringList{"key: gl"+QString("c ")+grafana};}
  {const auto bot=QString("123456:")+"ABC-DEF1234ghIkl-zyx57W2v1u123ew11";
   QTest::newRow("a Telegram bot token")<<"bot "+bot<<QStringList{"key"}<<QStringList{"key: "+bot};
   QTest::newRow("a Telegram bot API URL")<<"https://api.telegram.org/bot"+bot+"/getMe"<<QStringList{"key"}<<QStringList{"key: https://api.telegram.org/bot"+bot+"/getMe"};}
  QTest::newRow("a Slack webhook cut short or masked stays visible")<<"https://hooks.slack.com/services/T00000000 https://hooks.slack.com/services/T00000000/B00000000/"+QString(24,'X')<<QStringList{"key"}<<QStringList{};
  {const auto none=QString("eyJ0eXAiOiJKV1QiLCJhbGciOiJub25lIn0.")+"eyJzdWIiOiIxIn0.";
   QTest::newRow("an unsigned JWT with typ first stays visible")<<"TOKEN="+none<<QStringList{"key"}<<QStringList{};}
  // Sol on #1903, round 2.
  QTest::newRow("a numeric password split before its @")<<"postgres://alice:12"+QString("34 @db/prod")<<QStringList{"key"}<<QStringList{"key: postgres://alice:12"+QString("34 @db/prod")};
  QTest::newRow("a password before a bracket and its @")<<"url postgres://alice:12"+QString("34)@db/prod")<<QStringList{"key"}<<QStringList{"key: postgres://alice:12"+QString("34)@db/prod")};
  QTest::newRow("a symbol password in nested JSON")<<"[{\"password\":\"R!$^"+QString("&*()#\"}]")<<QStringList{"key"}<<QStringList{"key: [{\"password\":\"R!$^"+QString("&*()#\"}]")};
  QTest::newRow("a JSON password whose closing quote is its own word")<<"{\"password\":\"Hn4!vQ8"+QString("zR2#wLp \"}")<<QStringList{"key"}<<QStringList{"key: {\"password\":\"Hn4!vQ8"+QString("zR2#wLp")};
  QTest::newRow("a password in a query inside a quoted URL")<<"{\"url\":\"https://db.example.test/x?user=a&password="+QString("Hn4vQ8zR2wLp\"}")<<QStringList{"key"}<<QStringList{"key: {\"url\":\"https://db.example.test/x?user=a&password="+QString("Hn4vQ8zR2wLp\"}")};
  QTest::newRow("an @ in a URL's query is no password")<<"http://localhost:3000?owner=ops@example.test"<<QStringList{"key"}<<QStringList{};
  {const auto dsn=QString("https://8f2c41d0")+"7b9e4a63@o41872.ingest.sentry.io/552";
   QTest::newRow("a Sentry DSN")<<"dsn "+dsn<<QStringList{"key"}<<QStringList{"key: "+dsn};
   QTest::newRow("a Sentry DSN split after its scheme by recognition")<<"SENTRY_DSN=https: "+dsn.mid(6)<<QStringList{"key"}<<QStringList{"key: SENTRY_DSN=https: "+dsn.mid(6)};
   QTest::newRow("a secret-named URL with a key in its userinfo")<<"ANALYTICS_TOKEN=https://"+QString("q9Lm2Vx7Tz4R")+"@collect.example.test/1"<<QStringList{"key"}<<QStringList{"key: ANALYTICS_TOKEN=https://"+QString("q9Lm2Vx7Tz4R")+"@collect.example.test/1"};}
  QTest::newRow("a database URL with a username alone stays visible")<<"DATABASE_DSN=postgresql://reporting@localhost/analytics"<<QStringList{"key"}<<QStringList{};
  QTest::newRow("a Sentry-like host or path that is no DSN stays visible")<<"https://8f2c41d07b9e4a63@notsentry.io/552 https://example.test/docs/https://8f2c41d07b9e4a63@o1.ingest.sentry.io/1"<<QStringList{"key"}<<QStringList{};
  {const auto dsn=QString("https://8f2c41d0")+"7b9e4a63@o41872.ingest.sentry.io/552";
   QTest::newRow("a Sentry DSN in a CSV row read as one word")<<"production,"+dsn<<QStringList{"key"}<<QStringList{"key: production,"+dsn};}
  // #1913, #1914, #1915: follow-ups to #1894.
  QTest::newRow("a bracketed IPv6 address with a port and prefix")<<"listen [2001:db8::84]:443/64 now"<<QStringList{"ip"}<<QStringList{"ip: [2001:db8::84]:443/64"};
  QTest::newRow("a bracketed IPv6 address with a port")<<"peer [2001:db8::c4]:443"<<QStringList{"ip"}<<QStringList{"ip: [2001:db8::c4]:443"};
  QTest::newRow("an IPv6 address with 0 read as @")<<"route fe8@::5921:35ff:fe2a:ffb5/64"<<QStringList{"ip"}<<QStringList{"ip: fe8@::5921:35ff:fe2a:ffb5/64"};
  QTest::newRow("an IPv6 address with 1 read as i")<<"link fe80::4fic:afff:fe60:3513"<<QStringList{"ip"}<<QStringList{"ip: fe80::4fic:afff:fe60:3513"};
  QTest::newRow("an IPv4 CIDR with 0 read as @")<<"net 198.51.10@.223/24"<<QStringList{"ip"}<<QStringList{"ip: 198.51.10@.223/24"};
  QTest::newRow("a bracketed IPv6 address with O read for 0 and a five-digit port")<<"peer [2001:db8::ABOD]:54321"<<QStringList{"ip"}<<QStringList{"ip: [2001:db8::ABOD]:54321"};
  {const auto spaced=QString("{\"password\":\"N4!&v")+" red fox\"}";
   QTest::newRow("a quoted JSON password of three words")<<spaced<<QStringList{"key"}<<QStringList{"key: "+spaced};}
  {const auto entry=QString("[{\"password\":\"N4!&v")+" red fox\"},";
   QTest::newRow("a quoted JSON password ending an array entry")<<entry<<QStringList{"key"}<<QStringList{"key: "+entry};}
  QTest::newRow("a detached value before closing brackets")<<"\"password\": \"RedF"+QString("ox42\" }]")<<QStringList{"key"}<<QStringList{"key: \"RedF"+QString("ox42\"")};
  QTest::newRow("an IPv6 address after a user name")<<"ssh alice@2001:db8::1"<<QStringList{"ip"}<<QStringList{"ip: alice@2001:db8::1"};
  QTest::newRow("an IPv4 CIDR with a group read as @ or i")<<"nets 192.168.@.10/24 192.168.i.10/24"<<QStringList{"ip"}<<QStringList{"ip: 192.168.@.10/24","ip: 192.168.i.10/24"};
  {const auto spaced=QString("{\"password\":\"N4!&v")+" blue-lake\"}";
   QTest::newRow("a quoted JSON password with a space in it")<<spaced<<QStringList{"key"}<<QStringList{"key: "+spaced};}
  QTest::newRow("an address is still an address")<<"mail ops@10.0.0.2 now"<<QStringList{"ip","email"}<<QStringList{"ip: ops@10.0.0.2"};
  {const auto first=QString("{\"url\":\"https://db.example.test/x?password=")+"Hn4vQ8zR2wLp\"}";
   QTest::newRow("a password as the first query parameter in JSON")<<first<<QStringList{"key"}<<QStringList{"key: "+first};
   const auto split=QString("{\"password\":\"v!&R8z")+"2wLp";
   QTest::newRow("a quoted password whose closing quote is split off")<<split+" \"}"<<QStringList{"key"}<<QStringList{"key: "+split};}
  QTest::newRow("a quoted URL with a port stays visible")<<"\"http://localhost:3000\" (http://localhost:8080)"<<QStringList{"key"}<<QStringList{};
  QTest::newRow("a numeric PIN")<<"DB_PIN="+QString("82")+"9413"<<QStringList{"key"}<<QStringList{"key: DB_PIN="+QString("82")+"9413"};
  for(const auto& form:{QString("“PASSWORD”=R!$^&*()#"),QString("12PASSWORD=R!$^&*()#"),QString("{\"password\":\"R!$^&*()#\"}")})
   QTest::newRow(qPrintable("a symbol password in "+form.left(4)))<<form<<QStringList{"key"}<<QStringList{"key: "+form};
  {const auto gitlab=QString("gl")+"pat-"+"xY7zA9bC1dE3fG5hJ7kL";
   QTest::newRow("a GitLab token before a masked word")<<"token "+gitlab+" XXXXXX"<<QStringList{"key"}<<QStringList{"key: "+gitlab+" XXXXXX"};}
  {const auto trusted=QString("-----BEGIN TRUSTED CERTIFICATE-----"),priv=QString("-----BEGIN RSA PRIV")+"ATE KEY-----",privEnd=QString("-----END RSA PRIV")+"ATE KEY-----";
   QTest::newRow("a trusted certificate does not close on another label")<<trusted+" | MIIDdzCCAl+gAwIBAgIEAgAAuTAN | -----END CERTIFICATE----- | "+priv+" | MIIEowIBAAKCAQEAHrLx06iBCd5VNAle01lpMw | "+privEnd<<QStringList{"key"}<<QStringList{"key: "+priv+" MIIEowIBAAKCAQEAHrLx06iBCd5VNAle01lpMw "+privEnd};}
  {const auto none=QString("eyJ0eXAiOiJKV1QiLCJhbGciOiJub25lIn0.")+"eyJzdWIiOiIxIn0.";
   QTest::newRow("an unsigned JWT in quotes before words stays visible")<<"TOKEN=\""+none+"\", see docs"<<QStringList{"key"}<<QStringList{};}
  {const auto azure=QString("https://prod-12.westus.logic.azure.com/workflows/abc/triggers/manual/paths/invoke?api-version=2016-06-01&a=1&b=2&c=3&sp=%2Ftriggers&sv=1.0&sig=")+"q9Lm2Vx7Tz4Rb8Nc1Kp6Wd3Hs5";
   QTest::newRow("an Azure webhook with many parameters")<<azure<<QStringList{"key"}<<QStringList{"key: "+azure};}
  {const auto chat=QString("https://chat.googleapis.com/v1/spaces/AAA/messages?key=")+"AIzaSyDdI0hCZtE6vySjMm"+"&token="+QString(16,'X');
   QTest::newRow("a Google Chat webhook with one real credential")<<chat<<QStringList{"key"}<<QStringList{"key: "+chat};}
  QTest::newRow("hex run with no word about it")<<"value "+hexRun<<all<<QStringList{"key: value "+hexRun};
  // #1895: Patrick's decoy page. A hex run beside a hash word is a digest; a secret word beside it wins.
  {const auto sha1=QString("efd984b6b1813c2c344524c7")+"8d8f21a76afb9fab",sha256=QString("47a74f445ca32dc645e3be45b37a6937")+"d105dae65638df71a251c0d0608b117d";
   QTest::newRow("a hex digest after its hash word stays visible")<<"sha256 "+hexRun<<all<<QStringList{};
   QTest::newRow("a Git SHA cell stays visible")<<"Git SHA "+sha1<<all<<QStringList{};
   QTest::newRow("a SHA-256 cell stays visible")<<"SHA-256 "+sha256<<all<<QStringList{};
   QTest::newRow("a commit line stays visible")<<"commit "+sha1+" (HEAD -> nightly)"<<all<<QStringList{};
   QTest::newRow("a digest with its algorithm in the word stays visible")<<"image@sha256:"+sha256<<all<<QStringList{};
   QTest::newRow("a secret word beats a hash word")<<"SECRET_SHA256="+sha256<<all<<QStringList{"key: SECRET_SHA256="+sha256};
   QTest::newRow("a signing key beside a digest stays covered")<<"signing key "+sha256+" sha256"<<all<<QStringList{"key: key "+sha256+" sha256"};}
  QTest::newRow("a version is not an IP address")<<"Version string v5.8.4.103"<<all<<QStringList{};
  QTest::newRow("a date and time is not a phone")<<"Date/time 2026-11-22 14:03:59.123"<<all<<QStringList{};
  QTest::newRow("a ZIP+4 code is not a phone")<<"Room 555-B, Qty 1,234,567, ZIP 71674-4468"<<all<<QStringList{};
  QTest::newRow("an ISBN-13 is not a phone or card")<<"ISBN-13 978-4-579-64374-5 and 9784579643745"<<all<<QStringList{};
  // Sol on #1901.
  QTest::newRow("a Brazilian mobile shaped like a ZIP+4 is a phone")<<"Celular 91234-5678"<<all<<QStringList{"phone: 91234-5678"};
  QTest::newRow("a ZIP+4 after a state code is not a phone")<<"Austin, TX 78701-4468"<<all<<QStringList{};
  QTest::newRow("a phone after a numbered label is a phone")<<"Phone2:202-555-0143"<<all<<QStringList{"phone: Phone2:202-555-0143"};
  QTest::newRow("a spaced ISBN is not a phone")<<"ISBN 978 4 579 64374 5"<<all<<QStringList{};
  {const auto hex=QString("47a74f445ca32dc645e3be45b37a6937")+"d105dae65638df71a251c0d0608b117d";
   QTest::newRow("a camelCase secret name beats a hash word")<<"clientSecret = "+hex+" // SHA-256"<<all<<QStringList{"key: clientSecret = "+hex+" // SHA-256"};}
  {const auto masked=QString("sk")+"_li"+"ve_"+QString(32,'X')+"9aB3dE5fG7hJ";
   // #1894: a run of X no key holds marks a masked display, whose tail is meant to be seen.
   QTest::newRow("a masked key with a tail shown stays visible")<<"key "+masked<<all<<QStringList{};}
  QTest::newRow("mostly zeros and the rest a token stays covered")<<"TOKEN "+QString(24,'0')+"RRaabb"<<QStringList{"key"}<<QStringList{"key: TOKEN "+QString(24,'0')+"RRaabb"};
  // Sol on #1901, round 2.
  QTest::newRow("a Brazilian mobile after a country code word is a phone")<<"Celular BR 91234-5678"<<all<<QStringList{"phone: 91234-5678"};
  QTest::newRow("a bare ZIP+4 is not a phone")<<"Ship to 71674-4468"<<all<<QStringList{};
  QTest::newRow("a phone after a two-digit label is a phone")<<"Phone12:202-555-0143"<<all<<QStringList{"phone: Phone12:202-555-0143"};
  QTest::newRow("a phone after an ISBN-10 ending in X is a phone")<<"ISBN-10: 0-8044-2957-X 202-555-0143"<<all<<QStringList{"phone: 202-555-0143"};
  QTest::newRow("a phone after an ISBN-10 on its line is a phone")<<"ISBN-10: 0-306-40615-2, 202-555-0143"<<all<<QStringList{"phone: 202-555-0143"};
  {const auto sha=QString("efd984b6b1813c2c344524c7")+"8d8f21a76afb9fab";
   QTest::newRow("a camelCase digest label leaves its hash visible")<<"gitSha: "+sha<<all<<QStringList{};}
  QTest::newRow("a phone after an ISBN on its line is a phone")<<"ISBN 978-4-579-64374-5, phone 202-555-0143"<<all<<QStringList{"phone: 202-555-0143"};
  {const auto hex=QString("47a74f445ca32dc645e3be45b37a6937")+"d105dae65638df71a251c0d0608b117d";
   QTest::newRow("an acronym secret name beats a hash word")<<"clientAPISecret = "+hex+" // SHA-256"<<all<<QStringList{"key: clientAPISecret = "+hex+" // SHA-256"};}
  QTest::newRow("a placeholder Stripe key before prose stays visible")<<QString("sk")+"_li"+"ve_"+QString(32,'X')+" was a redacted example"<<all<<QStringList{};
  QTest::newRow("a placeholder after its name stays visible")<<"API_TOKEN="+QString(32,'X')<<QStringList{"key"}<<QStringList{};
  QTest::newRow("a phone after a label's colon is still a phone")<<"Tel:+1 202 555 0143"<<all<<QStringList{"phone: Tel:+1 202 555 0143"};
  {const auto stripeMask=QString("sk")+"_li"+"ve_"+QString(24,'X'),awsMask=QString("AK")+"IA"+QString(16,'X'),partly=QString("sk")+"_li"+"ve_"+"51HqZK"+QString(18,'X');
   QTest::newRow("a placeholder Stripe key stays visible")<<"Placeholder key "+stripeMask<<all<<QStringList{};
   QTest::newRow("a placeholder AWS key stays visible")<<"Placeholder AWS "+awsMask<<all<<QStringList{};
   QTest::newRow("asterisks and zeros are placeholders too")<<"token "+QString(32,'*')+" id "+QString(32,'0')<<all<<QStringList{};
   QTest::newRow("a masked key stays visible")<<"key "+partly<<all<<QStringList{};}
  // #2877: punctuation after a plain base64 secret, and a label read into its word.
  {const auto secret=QString("H1KjgtQbv4bIqfhTvdxpg/")+"x+Cm4idBlccGCxAgiC3Lb0";
   QTest::newRow("base64 before a comma")<<"see "+secret+", then"<<all<<QStringList{"key: see "+secret+","};
   QTest::newRow("base64 before a full stop")<<secret+"."<<all<<QStringList{"key: "+secret+"."};
   QTest::newRow("base64 before a colon")<<secret+": the new one"<<all<<QStringList{"key: "+secret+":"};
   QTest::newRow("base64 with its label in one word")<<"private:"+secret+" | Contact:"+secret+","<<all<<QStringList{"key: private:"+secret,"key: Contact:"+secret+","};
   QTest::newRow("a label before base64 stays visible")<<"payload: "+secret+", | the payload: "+secret+","<<all<<QStringList{"key: "+secret+",","key: "+secret+","};
   // Capitals are counted in the secret alone, so a long label or a comma can't hide one that has few.
   const auto few=QString("aB1c+dE2f/gH3i+jK4l/")+"mN5o+pQ6r/sT7u+vW8x/";
   QTest::newRow("base64 with few capitals before a comma")<<few+", | private:"+few+"yZ9A | authorization_val:"+secret<<all<<QStringList{"key: "+few+",","key: private:"+few+"yZ9A","key: authorization_val:"+secret};
   QTest::newRow("an SSH key's fingerprint stays visible")<<"ED25519 key fingerprint is SHA256:"+secret+". | 256 SHA256:"+secret+" lab@d69 (ED25519)"<<all<<QStringList{};
   QTest::newRow("a data URI, a URL and a line of code are no label and secret")<<QString("data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg==")
    +" | https://localhost/API/V2/Users/GetItemById123 | localhost:3000/API/V2/Users/GetItemById123"
    +" | ORT_API2_STATUS(CreateSessionFromArray, _In_ const OrtEnv* env,"<<all<<QStringList{};
   QTest::newRow("a list of short names and numbers is no key")<<"Team Alpha 3, Team Bravo 2, Team Charlie 11, Team Delta 4, | Ryzen 7 7840U, 32GB, NVMe, USB4, HDMI 2.1, WiFi6E, BT5.3,"<<all<<QStringList{};}
  // Small and large text read a label or a stray sign into a value.
  {const auto body=QString("aB3dE5fG7h")+"J9kL1mN3pQ5r",slack=QString("xo")+"xb-019224920849-166593288492-eTPSKJ4IrXXeuHNBAJ78BeOf";
   QTest::newRow("a GitLab token with its l read as a bar")<<"token g|"+QString("pat-")+body<<all<<QStringList{"key: g|pat-"+body};
   QTest::newRow("a Slack token with its label in one word")<<"Ref"+slack<<all<<QStringList{"key: Ref"+slack};
   QTest::newRow("words that end like a token's start are no key")<<"Frisk_test_Case12345678 | Disk_live_Report20261124 | Disk_live_Report20261124 Run All Tests | Work_test_Run12345678 Passed All Checks"<<all<<QStringList{};}
  QTest::newRow("a phone with its first space read as a tilde")<<"020~ 7946 0958 | 020~7946 0958 | 020~79460958 | +44~ 20 7946 0958"<<all<<QStringList{"phone: 020~ 7946 0958","phone: 020~7946 0958","phone: 020~79460958","phone: +44~ 20 7946 0958"};
  QTest::newRow("a phone with its label in one word")<<"Ref020 7946 0958 | Ref020 79460958, | Ref+1 202 555 0142"<<all<<QStringList{"phone: Ref020 7946 0958","phone: Ref020 79460958,","phone: Ref+1 202 555 0142"};
  QTest::newRow("a range or a numbered name is no phone")<<"0900~1800 | 010~ 20 30 | Page012 3456 | Room101 2026 | Take+2 100 200 | Unit020 7946 | Unit020 7946, 2026 | Page012 3456, 7890 | Take+2 100 200, 300 | 010~ 20 30, 1234 | 01024~65535"<<all<<QStringList{};
  QTest::newRow("base64 run")<<"value "+base64Run<<all<<QStringList{"key: value "+base64Run};
  QTest::newRow("a long path is not a run")<<"cd /usr/share/tesseract-ocr/5/tessdata/configs"<<all<<QStringList{};
  QTest::newRow("only the categories asked for")<<"mail a@example.com or call +1 202 555 0143"<<QStringList{"phone"}<<QStringList{"phone: +1 202 555 0143"};
  QTest::newRow("Unicode digits and full-width forms")<<"Call ٥٥٥ ١٢٣ ٤٥٦٧ or ５５５-１２３-４５６７"<<all<<QStringList{"phone: ٥٥٥ ١٢٣ ٤٥٦٧","phone: ５５５-１２３-４５６７"};
  // #1941 (fuzz groups 1, 4, 8 and 10): secrets in forms the setting rule did not read. Built in pieces
  // at run time: the repository's secret scan reads every branch.
  {const auto pw=QString("Crane")+"7"+"Queue",strong=QString("Wel")+"come"+"2024!";const QStringList key{"key"};
   QTest::newRow("a MySQL password glued to -p")<<"$ mysql -u root -p"+pw+" -h db"<<key<<QStringList{"key: -p"+pw};
   QTest::newRow("a password flag with an equals sign")<<"$ mysqldump --user=app --password="+pw+" shop"<<key<<QStringList{"key: --password="+pw};
   QTest::newRow("a token flag and its value")<<"$ deploy --token "+pw+" --region eu"<<key<<QStringList{"key: "+pw};
   QTest::newRow("a password-stdin flag names no value")<<"$ docker login --password-stdin registry.example.com"<<key<<QStringList{};
   const auto user=QString("alice")+":"+pw,fetch=QString("cu")+"rl";
   QTest::newRow("curl's user and password")<<"$ "+fetch+" -u "+user+" https://api.example.com/v1/me"<<key<<QStringList{"key: "+user};
   QTest::newRow("docker's user and group are no password")<<"$ docker run -u 1000:1000 alpine"<<key<<QStringList{};
   QTest::newRow("redis-cli -a")<<"$ redis-cli -h cache -a "+pw+" ping"<<key<<QStringList{"key: "+pw};
   QTest::newRow("a registry login's -p")<<"$ docker login -u alice -p "+pw+" registry.example.com"<<key<<QStringList{"key: "+pw};
   QTest::newRow("sshpass -p")<<"$ sshpass -p "+pw+" ssh deploy@nas"<<key<<QStringList{"key: "+pw};
   QTest::newRow("a Java system property")<<"$ java -Dspring.datasource.password="+pw+" -jar app.jar"<<key<<QStringList{"key: -Dspring.datasource.password="+pw};
   QTest::newRow("nmcli's password word")<<"$ nmcli device wifi connect HomeNet password "+pw<<key<<QStringList{"key: "+pw};
   QTest::newRow("a .netrc password")<<"machine api.github.com login alice password "+pw<<key<<QStringList{"key: "+pw};
   QTest::newRow("SQL WITH PASSWORD")<<"CREATE USER app WITH PASSWORD '"+pw+"';"<<key<<QStringList{"key: '"+pw+"';"};
   QTest::newRow("a name glued to its program")<<"$ PGPASSWORD="+pw+" psql -h db"<<key<<QStringList{"key: PGPASSWORD="+pw};
   QTest::newRow("a word ending in pass is no name")<<"BYPASS=enabled"<<key<<QStringList{};
   const auto shortValue=QString("708dWgW5")+"kQ2z"+"P9mLx4"+"Rt7Bv",uuid=QString("4e4cff2d")+"-1a2b-4c3d-9e8f-"+"0a1b2c3d4e5f",secretLabel=QString("Secret")+" Ke"+"y: ",apiLabel=QString("API")+" Ke"+"y: ";
   QTest::newRow("a two-word label with a short value")<<secretLabel+shortValue<<key<<QStringList{"key: "+shortValue};
   QTest::newRow("a two-word label with a UUID")<<apiLabel+uuid<<key<<QStringList{"key: "+uuid};
   QTest::newRow("a password before more words")<<"Temporary password: "+strong+" (please change it)"<<key<<QStringList{"key: "+strong};
   QTest::newRow("a password before the sentence goes on")<<"Your temporary password is "+strong+". Change it soon."<<key<<QStringList{"key: "+strong+"."};
   QTest::newRow("a quoted password inside an object")<<"{ password: \""+pw+"\", port: 5432 }"<<key<<QStringList{"key: \""+pw+"\","};
   QTest::newRow("a password rule in prose stays visible")<<"Password: must be at least 8 characters"<<key<<QStringList{};
   QTest::newRow("a password policy stays visible")<<"The password policy requires 12 characters"<<key<<QStringList{};
   QTest::newRow("a Wi-Fi psk")<<"802-11-wireless-security.psk: orchard-lantern"<<key<<QStringList{"key: orchard-lantern"};
   QTest::newRow("a passphrase of words")<<"wpa_passphrase=correct horse battery staple"<<key<<QStringList{"key: wpa_passphrase=correct horse battery staple"};
   QTest::newRow("a German label")<<"Passwort: "+pw<<key<<QStringList{"key: "+pw};
   QTest::newRow("a French label of three words")<<"Mot de passe : "+strong<<key<<QStringList{"key: "+strong};
   // #3788: compound German, French, Spanish and other non-English Wi-Fi / WLAN password labels.
   const auto dePw=QString("B3rlin")+"#Netz26",frPw=QString("Ly0n")+"#Fibre26",esPw=QString("Madr1d")+"#Red26";
   QTest::newRow("a German WLAN Passwort label")<<"WLAN Passwort: "+dePw<<key<<QStringList{"key: "+dePw};
   QTest::newRow("a hyphenated German WLAN-Passwort label")<<"WLAN-Passwort: "+dePw<<key<<QStringList{"key: "+dePw};
   QTest::newRow("a German WLAN Kennwort label")<<"WLAN Kennwort: "+dePw<<key<<QStringList{"key: "+dePw};
   QTest::newRow("a German WLAN-Schlüssel label")<<QString::fromUtf8("WLAN-Schlüssel: ")+dePw<<key<<QStringList{"key: "+dePw};
   QTest::newRow("a German Netzwerkschlüssel label")<<QString::fromUtf8("Netzwerkschlüssel: ")+dePw<<key<<QStringList{"key: "+dePw};
   QTest::newRow("a French Mot de passe Wi-Fi label")<<"Mot de passe Wi-Fi : "+frPw<<key<<QStringList{"key: "+frPw};
   QTest::newRow("a French Mot de passe du Wi-Fi label")<<"Mot de passe du Wi-Fi : "+frPw<<key<<QStringList{"key: "+frPw};
   QTest::newRow("a French Clé Wi-Fi label")<<QString::fromUtf8("Clé Wi-Fi : ")+frPw<<key<<QStringList{"key: "+frPw};
   QTest::newRow("a Spanish Contraseña Wi-Fi label")<<QString::fromUtf8("Contraseña Wi-Fi: ")+esPw<<key<<QStringList{"key: "+esPw};
   QTest::newRow("a Spanish Contraseña de Wi-Fi label")<<QString::fromUtf8("Contraseña de Wi-Fi: ")+esPw<<key<<QStringList{"key: "+esPw};
   QTest::newRow("a Spanish Contraseña del Wi-Fi label")<<QString::fromUtf8("Contraseña del Wi-Fi: ")+esPw<<key<<QStringList{"key: "+esPw};
   QTest::newRow("a Spanish Clave Wi-Fi label")<<"Clave Wi-Fi: "+esPw<<key<<QStringList{"key: "+esPw};
   QTest::newRow("a stacked Spanish Contraseña Wi-Fi label")<<QString::fromUtf8("Contraseña Wi-Fi: | ")+esPw<<key<<QStringList{"key: "+esPw};
   QTest::newRow("a stacked German WLAN Passwort label")<<"WLAN Passwort: | "+dePw<<key<<QStringList{"key: "+dePw};
   QTest::newRow("a stacked French Mot de passe Wi-Fi label")<<"Mot de passe Wi-Fi : | "+frPw<<key<<QStringList{"key: "+frPw};
   QTest::newRow("a glued Spanish Contraseña Wi-Fi label")<<QString::fromUtf8("Contraseña Wi-Fi:")+esPw<<key<<QStringList{"key: Wi-Fi:"+esPw};
   QTest::newRow("a glued French Mot de passe Wi-Fi label")<<"Mot de passe Wi-Fi:"+frPw<<key<<QStringList{"key: Wi-Fi:"+frPw};
   QTest::newRow("a French label with colon glued to value")<<"Mot de passe du Wi-Fi :"+frPw<<key<<QStringList{"key: :"+frPw};
   QTest::newRow("a glued German WLAN-Passwort label")<<"WLAN-Passwort:"+dePw<<key<<QStringList{"key: WLAN-Passwort:"+dePw};
   QTest::newRow("a Tesseract misread Spanish Wi-Fi label")<<"Contrasefia Wi-Fi: "+esPw<<key<<QStringList{"key: "+esPw};
   QTest::newRow("a Tesseract misread German WLAN-Schlüssel label")<<"WLAN-Schlissel: "+dePw<<key<<QStringList{"key: "+dePw};
   QTest::newRow("a CJK Wi-Fi password label")<<QString::fromUtf8("Wi-Fi密码：")+pw<<key<<QStringList{QString::fromUtf8("key: Wi-Fi密码：")+pw};
   QTest::newRow("a Greek Wi-Fi password label glued without space")<<QString::fromUtf8("Wi-Fiκωδικός: ")+pw<<key<<QStringList{"key: "+pw};
   QTest::newRow("a German Wi-Fi passphrase of words")<<"WLAN Passwort: "+QString("blauer berg fluss stein")<<key<<QStringList{"key: blauer berg fluss stein"};
   // #3788 guards: ordinary German, French and Spanish text mentioning Wi-Fi or a password, and Ruby/Elixir symbols, stay visible.
   QTest::newRow("Ruby has_secure_token symbol stays visible")<<"has_secure_token :auth_token"<<key<<QStringList{};
   QTest::newRow("Ruby has_secure_password symbol stays visible")<<"has_secure_password :recovery_password"<<key<<QStringList{};
   QTest::newRow("Elixir field symbol stays visible")<<"field :token, :binary"<<key<<QStringList{};
   QTest::newRow("German Wi-Fi prose stays visible")<<QString::fromUtf8("Das WLAN Passwort finden Sie auf der Rückseite des Routers.")<<key<<QStringList{};
   QTest::newRow("German WLAN name stays visible")<<"WLAN Name: Buero-Nord"<<key<<QStringList{};
   QTest::newRow("German password policy stays visible")<<"Passwort: muss mindestens 8 Zeichen lang sein"<<key<<QStringList{};
   QTest::newRow("French Wi-Fi prose stays visible")<<QString::fromUtf8("Ne partagez pas votre mot de passe Wi-Fi avec des inconnus.")<<key<<QStringList{};
   QTest::newRow("French Wi-Fi network name stays visible")<<QString::fromUtf8("Nom du Wi-Fi : Bureau-Nord")<<key<<QStringList{};
   QTest::newRow("French Wi-Fi security stays visible")<<QString::fromUtf8("Sécurité Wi-Fi : WPA2-PSK")<<key<<QStringList{};
   QTest::newRow("Spanish Wi-Fi prose stays visible")<<QString::fromUtf8("La contraseña Wi-Fi debe tener al menos 8 caracteres.")<<key<<QStringList{};
   QTest::newRow("Spanish Wi-Fi network name stays visible")<<"Nombre Wi-Fi: Oficina-Norte"<<key<<QStringList{};
   QTest::newRow("Spanish Wi-Fi security stays visible")<<"Seguridad Wi-Fi: WPA2-PSK"<<key<<QStringList{};
   QTest::newRow("a Russian label")<<QString::fromUtf8("Пароль: ")+pw<<key<<QStringList{"key: "+pw};
   QTest::newRow("a Chinese label glued to its value")<<QString::fromUtf8("密码：")+pw<<key<<QStringList{QString::fromUtf8("key: 密码：")+pw};
   QTest::newRow("a Polish label")<<QString::fromUtf8("Hasło: ")+pw<<key<<QStringList{"key: "+pw};
   QTest::newRow("an Arabic label")<<QString::fromUtf8("كلمة المرور: ")+pw<<key<<QStringList{"key: "+pw};
   const auto session=QString("k3j4h5g6f7d8s9a0")+"q1w2e3r4t5y6u7i8";
   QTest::newRow("a session cookie")<<"Cookie: sessionid="+session+";"<<key<<QStringList{"key: sessionid="+session+";"};
   // Group 4: diff signs.
   const auto aws=QString("AK")+"IAIOSFODNN7EXAMPL3";
   QTest::newRow("a key behind a diff's minus")<<"-"+aws<<key<<QStringList{"key: -"+aws};
   QTest::newRow("a key in a word diff")<<"{+"+aws+"+} [-REDACTED-]"<<key<<QStringList{"key: {+"+aws+"+}"};
   QTest::newRow("a setting behind a diff's plus")<<"+DB_PASSWORD="+pw+"!"<<key<<QStringList{"key: +DB_PASSWORD="+pw+"!"};
   // Group 10: token formats.
   const auto discord=QString("MTEyMzQ1Njc4OTAxMjM0NTY3")+".GhIjKl."+"aBcDeFgHiJkLmNoPqRsTuVwXyZ0123456789ab";
   QTest::newRow("a Discord bot token")<<"client.run('"+discord+"')"<<key<<QStringList{"key: client.run('"+discord+"')"};
   QTest::newRow("a dotted name is no Discord token")<<"see Microsoft.Extensions.ConfigurationBinderAndMore"<<key<<QStringList{};
   const auto age=QString("AGE-SECRET")+"-KEY-1"+"QPZRY9X8GF2TVDW0S3JN54KHCE6MUA7LQPZRY9X8GF2TVDW0S3JN54KHCE6MUA7LQPZRY9";
   QTest::newRow("an age secret key")<<age<<key<<QStringList{"key: "+age};
   const auto tailscale=QString("tskey")+"-auth-"+"kAbc123Def456GhiJ-AbcDef123456GhiJkl789MnoPqr012StuVwx";
   QTest::newRow("a Tailscale key")<<"$ tailscale up --authkey "+tailscale<<key<<QStringList{"key: "+tailscale};
   const auto bootstrap=QString("abcdef")+"."+"0123456789abcdef";
   QTest::newRow("a kubeadm token")<<"kubeadm token create printed "+bootstrap<<key<<QStringList{"key: "+bootstrap};
   // Group 8: 2FA setup keys, recovery codes and seed phrases.
   const auto totp=QString("JBSW Y3DP")+" EHPK 3PXP";
   QTest::newRow("a TOTP setup key under its label")<<"Can't scan it? Enter this key: | "+totp+" "+totp<<key<<QStringList{"key: "+totp+" "+totp};
   QTest::newRow("capitals with no key label stay visible")<<"Status | "+totp+" "+totp<<key<<QStringList{};
   QTest::newRow("recovery codes under their heading")<<"Recovery codes | 9f3k2-x7m1q ab4c5-dd8e2 | 4821 9034 | Download"<<key<<QStringList{"key: 9f3k2-x7m1q ab4c5-dd8e2","key: 4821 9034"};
   // #2987: a site's sentences between the heading and the codes.
   QTest::newRow("recovery codes after a sentence")<<"Recovery codes | Each code works once. Keep them in a safe place. | e2qz-swey 7r2p-b93p | 65kq-hsww 5k4g-6pfz | Download"<<key<<QStringList{"key: e2qz-swey 7r2p-b93p","key: 65kq-hsww 5k4g-6pfz"};
   QTest::newRow("recovery codes after two wrapped sentences")<<"Backup codes | Use a backup code to sign in when you don't have your | phone with you. | Each code works once, so cross it out after you use | it. | 1. 9f3k2-x7m1q | 2. ab4c5-dd8e2 | 3. k7p2m-3vw9z | Print"<<key<<QStringList{"key: 9f3k2-x7m1q","key: ab4c5-dd8e2","key: k7p2m-3vw9z"};
   QTest::newRow("recovery codes of digits after a sentence")<<"Backup codes | Keep these somewhere safe. | 1234 5678 | 9034 4821 | 7720 1946 | 3305 8812"<<key<<QStringList{"key: 1234 5678","key: 9034 4821","key: 7720 1946","key: 3305 8812"};
   QTest::newRow("long recovery codes of digits after a sentence")<<"Recovery codes | Keep these somewhere safe. | 48213907 | 90341128 | 77201946"<<key<<QStringList{"key: 48213907","key: 90341128","key: 77201946"};
   const auto joined=QString("57y2-xs97")+"c4jx-bpf3";
   QTest::newRow("two recovery codes read as one word")<<"Recovery codes | Each code works once. | "+joined+" | r3gs-7zjt hszm-j87j | 4pd3-2x7m pv3c-72by"<<key<<QStringList{"key: "+joined,"key: r3gs-7zjt hszm-j87j","key: 4pd3-2x7m pv3c-72by"};
   QTest::newRow("recovery codes under a heading with a word before it")<<"Your backup codes | Save these codes. They will not be shown again. | a1b2c3d4 e5f6a7b8 | c9d0e1f2 a3b4c5d6"<<key<<QStringList{"key: a1b2c3d4 e5f6a7b8","key: c9d0e1f2 a3b4c5d6"};
   QTest::newRow("recovery codes right under a heading with a word before it")<<"Your backup codes | a1b2c3d4 e5f6a7b8"<<key<<QStringList{"key: a1b2c3d4 e5f6a7b8"};
   QTest::newRow("the last recovery code after a sentence")<<"Recovery codes | One code is left. | e2qz-swey"<<key<<QStringList{"key: e2qz-swey"};
   const auto longKey=QString("482139-903411-772019-330588")+"-120455-661032-904417-285306";
   QTest::newRow("a long recovery key after a sentence")<<"Recovery key | Use this key to unlock the drive. | "+longKey<<key<<QStringList{"key: "+longKey};
   // Neon on #3000.
   const QString pair="e2qz-swey 7r2p-b93p | 65kq-hsww 5k4g-6pfz";const QStringList pairs{"key: e2qz-swey 7r2p-b93p","key: 65kq-hsww 5k4g-6pfz"};
   QTest::newRow("a sentence that goes on with two-factor")<<"Recovery codes | Use a recovery code to sign in with | two-factor authentication. | Keep these codes in a safe place. | "+pair<<key<<pairs;
   QTest::newRow("two-factor in the last row of a sentence")<<"Recovery codes | Use a recovery code to sign in with | two-factor authentication. | "+pair<<key<<pairs;
   QTest::newRow("a sentence that wraps after four words")<<"Recovery codes | Save these backup codes | in a safe place. | "+pair<<key<<pairs;
   QTest::newRow("a short sentence without its full stop")<<"Recovery codes | Each code works once | "+pair<<key<<pairs;
   QTest::newRow("half of the recovery codes read as one word each")<<"Recovery codes | Each code works once. | "+joined+" | r3gs-7zjthszm-j87j | 4pd3-2x7m pv3c-72by"<<key<<QStringList{"key: "+joined,"key: r3gs-7zjthszm-j87j","key: 4pd3-2x7m pv3c-72by"};
   QTest::newRow("a pair of digits read as one word")<<"Backup codes | Keep these somewhere safe. | 1234 5678 | 9034 4821 | 77201946 | 3305 8812"<<key<<QStringList{"key: 1234 5678","key: 9034 4821","key: 77201946","key: 3305 8812"};
   QTest::newRow("a long recovery key right under its heading")<<"Your recovery key | "+longKey<<key<<QStringList{"key: "+longKey};
   for(const auto* text:{"Use one of these codes when you cannot receive | SMS.","Use one of these codes to sign in without | 2FA."})
    QTest::newRow(text)<<QString("Recovery codes | ")+text+" | "+pair<<key<<pairs;
   for(const auto* text:{"Jeder Code gilt für eine | Anmeldung.","Bewahren Sie diese Codes | an einem sicheren Ort auf."})
    QTest::newRow(text)<<QString("Wiederherstellungscodes | ")+QString::fromUtf8(text)+" | "+pair<<key<<pairs;
   QTest::newRow("most pairs of digits read as one word")<<"Backup codes | Keep these somewhere safe. | 1234 5678 | 90344821 | 77201946 | 3305 8812 | 61920485 | 44018293"<<key<<QStringList{"key: 1234 5678","key: 90344821","key: 77201946","key: 3305 8812","key: 61920485","key: 44018293"};
   for(const auto* text:{"Two-step verification","Third-party apps","Order number Date Total"})
    QTest::newRow(text)<<QString("Recovery codes | You have used all of your codes. | ")+text+" | SKU-4821 | SKU-9034 | SKU-7720"<<key<<QStringList{};
   // A code of small letters alone beside a word.
   const QString plainCode="abcd-"+QString("efgh");
   QTest::newRow("recovery codes with their state after a sentence")<<"Recovery codes | Each code works once | "+plainCode+" Unused | e2qz-swey Unused | 7r2p-b93p Unused | 65kq-hsww Unused"<<key<<QStringList{"key: "+plainCode,"key: e2qz-swey","key: 7r2p-b93p","key: 65kq-hsww"};
   QTest::newRow("numbered recovery codes with their state")<<"Here are your new recovery codes | 1. "+plainCode+" unused | 2. e2qz-swey unused | 3. 7r2p-b93p unused"<<key<<QStringList{"key: "+plainCode,"key: e2qz-swey","key: 7r2p-b93p"};
   QTest::newRow("recovery codes under a heading with 2FA before it")<<"Your 2FA backup codes | e2qz-swey 7r2p-b93p"<<key<<QStringList{"key: e2qz-swey 7r2p-b93p"};
   // #3787: wrapped heading and/or explanation ending on a one-word line right after "recovery codes".
   QTest::newRow("recovery codes under a wrapped heading")<<"Backup Recovery | Codes | "+pair<<key<<pairs;
   QTest::newRow("recovery codes under a wrapped two-word heading")<<"Backup | Codes | "+pair<<key<<pairs;
   QTest::newRow("recovery codes under a wrapped heading and one-word explanation ending")<<"Backup Recovery | Codes | Save these single-use | recovery codes in a safe | place: | "+pair<<key<<pairs;
   QTest::newRow("recovery codes after an unpunctuated sentence row ending on one word")<<"Save these single-use | recovery codes in a safe | place: | "+pair<<key<<pairs;
   QTest::newRow("recovery codes after a sentence row ending on recovery codes and one word")<<"Keep your backup codes | safely: | "+pair<<key<<pairs;
   QTest::newRow("a wrapped heading with prose only stays visible")<<"Backup Recovery | Codes | Store them in a safe | place."<<key<<QStringList{};
   QTest::newRow("a wrapped heading before a table stays visible")<<"Backup Recovery | Codes | You have not generated any yet. | Part Number | SKU-4821 | SKU-9034 | SKU-7720"<<key<<QStringList{};
   QTest::newRow("an unpunctuated sentence before a table stays visible")<<"You have used all of your | recovery codes in a safe | place. | Part Number | SKU-4821 | SKU-9034 | SKU-7720"<<key<<QStringList{};
   QTest::newRow("a button and a table after a recovery sentence")<<"Recovery codes | You have not generated any recovery codes yet | Enable | Hardware inventory | Part Number | SKU-4821 | SKU-9034 | SKU-7720"<<key<<QStringList{};
   QTest::newRow("a command after a recovery sentence")<<"Recovery codes | Run the command below to rotate them. | sudo putgd-admin-rotate-backup-codes"<<key<<QStringList{};
   // What only stands further down is no code.
   QTest::newRow("a number and an order number after a recovery sentence")<<"Recovery codes | You have used all of your codes. | 48213907 | INV-2026"<<key<<QStringList{};
   QTest::newRow("numbers of a table after a recovery heading")<<"Recovery codes | You have used all of your codes. | Part Number | SKU-4821 | SKU-9034 | SKU-7720"<<key<<QStringList{};
   QTest::newRow("years after a recovery sentence")<<"Recovery codes | You have used all of your codes. | 2024 1200 | 2025 1400 | 2026 1550 | 2027 1700"<<key<<QStringList{};
   QTest::newRow("numbers right after a recovery sentence")<<"Recovery codes | You have used three of your codes this year. | 4821 1200 | 9034 1400"<<key<<QStringList{};
   QTest::newRow("amounts of different lengths after a recovery sentence")<<"Recovery codes | You have used all of your codes. | 120450 | 7200123 | 98114502 | 155099881"<<key<<QStringList{};
   QTest::newRow("words with a dash after a recovery sentence")<<"Recovery codes | They are the last way into your account. | well-known high-tech | read-only long-term | full-time part-time"<<key<<QStringList{};
   QTest::newRow("codes far below a recovery heading")<<"Recovery codes | Keep these somewhere safe. | They work once each. | Ask for new ones here. | We never send them by mail. | Nobody else should see them. | Write to us for help. | Part numbers follow below. | e2qz-swey 7r2p-b93p | 65kq-hsww 5k4g-6pfz"<<key<<QStringList{};
   QTest::newRow("prose after a recovery heading stays visible")<<"Recovery codes | Store them somewhere safe."<<key<<QStringList{};
   QStringList seed,expected;const QStringList phrase{"abandon","ability","able","about","above","absent","absorb","abstract","absurd","abuse","access","accident"};
   for(int i=0;i<phrase.size();++i){seed<<QString::number(i+1)+". "+phrase.at(i);expected<<"key: "+QString::number(i+1)+". "+phrase.at(i);if(i%3==2&&i+1<phrase.size())seed<<"|";}
   QTest::newRow("a numbered seed phrase")<<"Your recovery phrase | "+seed.join(' ')<<key<<expected;
   QTest::newRow("a short numbered list stays visible")<<"1. apples 2. bread 3. milk"<<key<<QStringList{};
   // Sol on #1952.
   const auto tail=QString("-ZXQ4")+"V7A=",wrapped=QString("Q7Z1hMJZ")+"pR4tW9xL2kV8nB3cD6fG1hJ5mK0qS7uY";
   QTest::newRow("a base64 tail starting with a dash stays with its token")<<"SIGNING_KEY="+wrapped+" | "+tail<<key<<QStringList{"key: SIGNING_KEY="+wrapped+" "+tail};
   QTest::newRow("a setting about a method is still a secret's")<<"API_TOKEN_METHOD=orchard"<<key<<QStringList{"key: API_TOKEN_METHOD=orchard"};
   QTest::newRow("a password flag's plain value")<<"$ deploy --password OrchardLantern"<<key<<QStringList{"key: OrchardLantern"};
   QTest::newRow("a password flag's digits")<<"$ deploy --password 7654"<<key<<QStringList{"key: 7654"};
   QTest::newRow("a quoted passphrase after a flag")<<"$ deploy --password='correct horse battery staple' --yes"<<key<<QStringList{"key: --password='correct horse battery staple'"};
   QTest::newRow("a region-shaped password under its label")<<"Mot de passe : us-east-1"<<key<<QStringList{"key: us-east-1"};
   QTest::newRow("a passphrase of eight words")<<"wpa_passphrase=one two three four five six seven eight"<<key<<QStringList{"key: wpa_passphrase=one two three four five six seven eight"};
   QTest::newRow("a lowercase setup key with a group of digits")<<"Setup key: | jbsw 2345 hpkp xpab"<<key<<QStringList{"key: jbsw 2345 hpkp xpab"};
  QTest::newRow("a setup key of letters alone")<<"Setup key: | JBSW YDPE HPKP XPAB"<<key<<QStringList{"key: JBSW YDPE HPKP XPAB"};
   QTest::newRow("a setup key over two rows")<<"Enter this key: | JBSW Y3DP | EHPK 3PXP"<<key<<QStringList{"key: JBSW Y3DP EHPK 3PXP"};
   QTest::newRow("recovery codes on the heading's row")<<"Recovery codes: MTAX-CKAP GHRQ-PLKD"<<key<<QStringList{"key: MTAX-CKAP GHRQ-PLKD"};
   const auto sid=QString("12dsfFdsf")+"bn23dsk",letters=QString("KgmBntgvf")+"RQhGHgdKW";
   QTest::newRow("a cookie after a direction marker")<<"> Cookie: sid="+sid<<key<<QStringList{"key: sid="+sid};
   QTest::newRow("a cookie of letters alone")<<"Cookie: sid="+letters<<key<<QStringList{"key: sid="+letters};
   const auto lettersOnly=QString("AK")+"IA"+"PQRSTUVWXYZABCDE";
   QTest::newRow("a letters-only key behind a diff's minus")<<"-"+lettersOnly<<key<<QStringList{"key: -"+lettersOnly};
   const auto lettersToken=QString("abcdef")+"."+"abcdefghijklmnop";
   QTest::newRow("a card behind a diff's minus")<<"-4111-1111-1111-1111"<<QStringList{"card"}<<QStringList{"card: -4111-1111-1111-1111"};
   // Sol round 2 on #1952.
   const auto quoteTail=QString("-ABCD")+"EFG=\"";
   QTest::newRow("a tail ending in padding and a quote stays with its token")<<"SIGNING_KEY=\""+wrapped+" | "+quoteTail<<key<<QStringList{"key: SIGNING_KEY=\""+wrapped+" "+quoteTail};
   QTest::newRow("a quoted passphrase of short words after a flag")<<"$ deploy --password='go ahead and continue'"<<key<<QStringList{"key: --password='go ahead and continue'"};
   QTest::newRow("a password that starts like a call")<<"Mot de passe : getPassword()"+QString("Crane7!")<<key<<QStringList{"key: getPassword()Crane7!"};
   QTest::newRow("a passphrase with a slash")<<"wpa_passphrase=orchard lantern/river stone"<<key<<QStringList{"key: wpa_passphrase=orchard lantern/river stone"};
   QTest::newRow("a setup key after lowercase words")<<"enter this key JBSW YDPE HPKP XPAB"<<key<<QStringList{"key: JBSW YDPE HPKP XPAB"};
   const auto first=QString("Orchard")+"123",second=QString("alice:")+"lantern9";
   QTest::newRow("two commands on one line")<<"$ sshpass -p "+first+" "+fetch+" -u "+second+" https://example.test"<<key<<QStringList{"key: "+first,"key: "+second};
   {QStringList repeated,expected;for(int i=1;i<=12;++i){const auto w=i<12?QStringLiteral("abandon"):QStringLiteral("about");repeated<<QString::number(i)+". "+w;expected<<"key: "+QString::number(i)+". "+w;if(i%3==0&&i<12)repeated<<"|";}
    QTest::newRow("a seed phrase with repeated words")<<"Secret Recovery Phrase | "+repeated.join(' ')<<key<<expected;}
   QTest::newRow("a phone beside a recovery code")<<"Recovery codes: MTAX-CKAP Phone: 212 555 0100"<<QStringList{"key","phone"}<<QStringList{"key: MTAX-CKAP","phone: 212 555 0100"};
   // Sol round 3 on #1952.
   QTest::newRow("a quoted password with an escaped quote")<<"$ sshpass -p \"orchard\\\" lantern stone\" ssh nas"<<key<<QStringList{"key: \"orchard\\\" lantern stone\""};
   QTest::newRow("a call with mismatched quotes is a password")<<"Mot de passe : check(\"Crane7!')"<<key<<QStringList{"key: check(\"Crane7!')"};
   QTest::newRow("a password with a run of asterisks in it")<<"$ sshpass -p 'River7 **** orchard' ssh nas"<<key<<QStringList{"key: 'River7 **** orchard'"};
   QTest::newRow("a setup key after its heading in capitals")<<"ENTER THIS KEY JBSW YDPE HPKP XPAB"<<key<<QStringList{"key: JBSW YDPE HPKP XPAB"};
   QTest::newRow("recovery codes after a colon of its own")<<"Recovery codes : MTAX-CKAP GHRQ-PLKD"<<key<<QStringList{"key: MTAX-CKAP GHRQ-PLKD"};
   QTest::newRow("numbered recovery codes on the heading's row")<<"Recovery codes: 1. MTAX-CKAP 2. GHRQ-PLKD"<<key<<QStringList{"key: MTAX-CKAP GHRQ-PLKD"};
   // Numbered lists of short lowercase words with no phrase label stay visible (Sr Manager on #1941).
   {const auto numbered=[](const QStringList& items,int perRow){QStringList out;for(int i=0;i<items.size();++i){out<<QString::number(i+1)+". "+items.at(i);if((i+1)%perRow==0&&i+1<items.size())out<<"|";}return out.join(' ');};
    const QStringList shopping{"apples","bread","milk","eggs","butter","cheese","rice","beans","onions","garlic","lemons","coffee"};
    const QStringList cooking{"flour","sugar","salt","yeast","water","butter","milk","eggs","vanilla","cocoa","honey","cream","nuts","oats"};
    const QStringList spelling{"because","friend","enough","through","thought","caught","island","answer","believe","receive","weird","height"};
    const QStringList tags{"linux","rust","python","docker","cloud","security","backend","testing","release","design","network","mobile"};
    QTest::newRow("a shopping list stays visible")<<"Shopping list | "+numbered(shopping,1)<<key<<QStringList{};
    QTest::newRow("ingredients stay visible")<<"Ingredients | "+numbered(cooking,2)<<key<<QStringList{};
    QTest::newRow("a spelling list stays visible")<<"Spelling words for Friday | "+numbered(spelling,3)<<key<<QStringList{};
    QTest::newRow("a tag list stays visible")<<"Popular tags | "+numbered(tags,4)<<key<<QStringList{};
    QStringList expected;for(int i=0;i<shopping.size();++i)expected<<"key: "+QString::number(i+1)+". "+shopping.at(i);
    QTest::newRow("the same words under a phrase label are covered")<<"Write down your 12-word phrase | "+numbered(shopping,3)<<key<<expected;}
   // Sol round 4 on #1952, and #1940's find.
   QTest::newRow("a quote after an escaped backslash closes the password")<<"$ sshpass -p \"orchard\\\\\" lantern"<<key<<QStringList{"key: \"orchard\\\\\""};
   QTest::newRow("a setup key with a group that reads as a word")<<"Setup key: | JBSW SCAN HPKP XPAB"<<key<<QStringList{"key: JBSW SCAN HPKP XPAB"};
   QTest::newRow("a qualified call with mismatched quotes is a password")<<"Mot de passe : os.check(\"Crane7!')"<<key<<QStringList{"key: os.check(\"Crane7!')"};
   QTest::newRow("a password flag's value with asterisks in it")<<"$ deploy --password='River7 **** orchard' --yes"<<key<<QStringList{"key: --password='River7 **** orchard'"};
   const auto fallback=QString("Crane7")+"Queue";
   QTest::newRow("a hardcoded fallback after an environment read")<<"db_password = os.Getenv(\"DB_PASSWORD\")+\""+fallback+"\""<<key<<QStringList{"key: os.Getenv(\"DB_PASSWORD\")+\""+fallback+"\""};
   QTest::newRow("a fallback after process.env")<<"API_KEY=process.env.KEY||\""+fallback+"99\""<<key<<QStringList{"key: API_KEY=process.env.KEY||\""+fallback+"99\""};
   QTest::newRow("a fallback ending in an escaped quote")<<"API_KEY=process.env.KEY||\""+fallback+"\\\"\""<<key<<QStringList{"key: API_KEY=process.env.KEY||\""+fallback+"\\\"\""};
   QTest::newRow("a fallback holding an escaped quote")<<"API_KEY=process.env.KEY||\"a\\\""+fallback+"\""<<key<<QStringList{"key: API_KEY=process.env.KEY||\"a\\\""+fallback+"\""};
   QTest::newRow("a quoted password of several words")<<"Password: \"Red7fox"+QString(" blue jay\" today")<<key<<QStringList{"key: \"Red7fox blue jay\""};
   QTest::newRow("a quoted passphrase after a password label")<<"Password: \"correct horse battery staple\" today"<<key<<QStringList{"key: \"correct horse battery staple\""};
   // A quote a backslash escapes closes nothing, in a later word or the first (CodeRabbit on #1952).
   QTest::newRow("a quoted password holding an escaped quote")<<"Password: \"Red7fox"+QString(" blue\\\" jay\" today")<<key<<QStringList{"key: \"Red7fox blue\\\" jay\""};
   QTest::newRow("a quoted password whose first word ends in an escaped quote")<<"Password: \"Red7fox"+QString("\\\" blue jay\" today")<<key<<QStringList{"key: \"Red7fox\\\" blue jay\""};
   // The closing quote matches the opening one, and an escape recognition split off still escapes (Sol on #1952).
   QTest::newRow("a quoted password holding an apostrophe")<<"Password: \"rockin'"+QString(" blue jay\" today")<<key<<QStringList{"key: \"rockin' blue jay\""};
   QTest::newRow("a quoted password whose escape is a word of its own")<<"Password: \"Red7fox"+QString(" blue \\ \" jay\" today")<<key<<QStringList{"key: \"Red7fox blue \\ \" jay\""};
   // #1964: quotes pasted from a document or a chat: straight opened and curly closed, curly, German and French;
   // a straight single quote is not closed by an apostrophe inside.
   QTest::newRow("a password opened straight and closed curly")<<"Password: \"Red7fox"+QString(" blue jay” today")<<key<<QStringList{"key: \"Red7fox blue jay”"};
   QTest::newRow("a password in curly quotes")<<"Password: “Red7fox"+QString(" blue jay” today")<<key<<QStringList{"key: “Red7fox blue jay”"};
   QTest::newRow("a password in German quotes")<<"Passwort: „Red7fox"+QString(" blaue Katze“ heute")<<key<<QStringList{"key: „Red7fox blaue Katze“"};
   QTest::newRow("a password in French quotes")<<"Mot de passe : «Red7fox"+QString(" bleu geai» merci")<<key<<QStringList{"key: «Red7fox bleu geai»"};
   QTest::newRow("an apostrophe does not close a single-quoted password")<<"Password: 'it’s"+QString(" Red7 fox' ok")<<key<<QStringList{"key: 'it’s Red7 fox'"};
   QTest::newRow("curl's password quoted after the user")<<QString("$ curl -")+"u ali"+"ce:'orch"+QString("ard lantern' https://example.test")<<key<<QStringList{QString("key: ali")+"ce:'orch"+"ard lantern'"};
   QTest::newRow("curl's password in double quotes after the user")<<QString("$ curl -")+"u ali"+"ce:\"orch"+QString("ard lantern\" https://example.test")<<key<<QStringList{QString("key: ali")+"ce:\"orch"+"ard lantern\""};
   QTest::newRow("smbclient's password quoted after the user")<<"$ smbclient //nas/share -U alice%'orchard"+QString(" lantern'")<<key<<QStringList{"key: alice%'orchard lantern'"};
   QTest::newRow("a password flag in curly quotes")<<"$ mysqldump --password=“orchard"+QString(" lantern” app")<<key<<QStringList{"key: --password=“orchard lantern”"};
   // Sol on #1969: a straight closer is preferred to a curly one inside; an apostrophe between letters is no
   // closer; the whole quoted password is judged; a masked token keeps its first word; outer quotes come off.
   QTest::newRow("a curly quote inside a straight-quoted password")<<"Password: \"river”"+QString(" orange cedar\" today")<<key<<QStringList{"key: \"river” orange cedar\""};
   QTest::newRow("a curly quote in a later word of a straight-quoted password")<<"Password: \"Red7fox"+QString(" ri”ver cedar\" today")<<key<<QStringList{"key: \"Red7fox ri”ver cedar\""};
   QTest::newRow("sshpass with a curly quote inside a straight-quoted password")<<"$ sshpass -p \"river”"+QString(" orange cedar\" ssh host")<<key<<QStringList{"key: \"river” orange cedar\""};
   QTest::newRow("curl's curly single-quoted password with an apostrophe")<<QString("$ curl -")+"u ali"+"ce:‘it’s"+QString(" Red7 fox’ https://example.test")<<key<<QStringList{QString("key: ali")+"ce:‘it’s Red7 fox’"};
   QTest::newRow("curl's quoted password with a short first word")<<QString("$ curl -")+"u ali"+"ce:'red"+QString(" blue lantern' https://example.test")<<key<<QStringList{QString("key: ali")+"ce:'red blue lantern'"};
   QTest::newRow("curl's quoted password whose first word is a placeholder word")<<QString("$ curl -")+"u ali"+"ce:'example"+QString(" lantern' https://example.test")<<key<<QStringList{QString("key: ali")+"ce:'example lantern'"};
   QTest::newRow("curl's glued user with a quoted password")<<QString("$ curl -")+"uali"+"ce:'red"+QString(" blue lantern' https://example.test")<<key<<QStringList{QString("key: -uali")+"ce:'red blue lantern'"};
   QTest::newRow("curl's --user= with a quoted password")<<QString("$ curl --")+"user=ali"+"ce:'red"+QString(" blue lantern' https://example.test")<<key<<QStringList{QString("key: --user=ali")+"ce:'red blue lantern'"};
   QTest::newRow("smbclient's quoted password with a short first word")<<"$ smbclient //nas/share -U alice%'red"+QString(" blue lantern'")<<key<<QStringList{"key: alice%'red blue lantern'"};
   QTest::newRow("a masked quoted token keeps its first word")<<"$ deploy --token=“river7"+QString("X **** cedar” now")<<key<<QStringList{"key: --token=“river7X"};
   QTest::newRow("a placeholder in French quotes with spaces")<<"Mot de passe : « TODO » merci"<<key<<QStringList{};
   QTest::newRow("a version in German quotes")<<"Passwort: „12.3.4“ heute"<<key<<QStringList{};
   QTest::newRow("curl's quoted password holding a double slash")<<QString("$ curl -")+"u ali"+"ce:'orch"+QString("ard // lantern' https://example.test")<<key<<QStringList{QString("key: ali")+"ce:'orchard // lantern'"};
   QTest::newRow("smbclient's quoted password holding a double slash")<<"$ smbclient //nas/share -U alice%'orchard"+QString(" // lantern'")<<key<<QStringList{"key: alice%'orchard // lantern'"};
   QTest::newRow("a spaced token flag in mixed quotes")<<"$ deploy --token \u201Cred"+QString(" blue lantern\" now")<<key<<QStringList{"key: \u201Cred blue lantern\""};
   QTest::newRow("an operator inside a quoted password")<<"$ sshpass -p 'red"+QString(" & lantern' ssh host")<<key<<QStringList{"key: 'red & lantern'"};
   QTest::newRow("a quote in the next command does not close the password")<<"$ sshpass -p \"river\u201D"+QString(" ssh host && printf \"%s\" ready")<<key<<QStringList{"key: \"river\u201D"};
   QTest::newRow("a quoted password of several words after the word password")<<"password \"Red7fox"+QString(" blue jay\" today")<<key<<QStringList{"key: \"Red7fox blue jay\""};
   QTest::newRow("a recovery code with a misread character")<<"Recovery codes | 9f3k2-x7m1q 6p4w2-g8q/v"<<key<<QStringList{"key: 9f3k2-x7m1q 6p4w2-g8q/v"};
   QTest::newRow("a recovery code with a misread character beside its dash")<<"Recovery codes | 9f3k2-x7m1q 6p4w2-/8q7v"<<key<<QStringList{"key: 9f3k2-x7m1q 6p4w2-/8q7v"};
   QTest::newRow("a fallback with an apostrophe")<<"db_password = os.Getenv(\"DB_PASSWORD\")+\"it's"+QString("private7")+"\""<<key<<QStringList{"key: os.Getenv(\"DB_PASSWORD\")+\"it'sprivate7\""};
   QTest::newRow("an environment read alone stays visible")<<"db_password = os.Getenv(\"DB_PASSWORD\")"<<key<<QStringList{};
   QTest::newRow("a kubeadm token of letters")<<"kubeadm join worker --token "+lettersToken<<key<<QStringList{"key: "+lettersToken};}
  QTest::newRow("ordinary prose matches nothing")<<"The quick brown fox jumps over 3 lazy dogs in 2026. | Version 1.2 shipped on Monday."<<all<<QStringList{};
  // #1940 (#1931 fuzz groups 3, 6, 17, 19): public hashes, IDs, signatures and noise are no keys; what
  // looks the same beside a secret's name, or with a word that makes no label, stays covered.
  {const auto key=QStringList{"key"};
   const auto h32=hexOf("e",32),h40=hexOf("c",40),h64=hexOf("s",64),b44=base64Of("w",43)+"=",b76=base64Of("x",76);
   const auto uuid=hexOf("u",8)+"-"+hexOf("v",4)+"-4"+hexOf("v",3)+"-8"+hexOf("q",3)+"-"+hexOf("r",12);
   QTest::newRow("a hexdump row stays visible")<<"00000010 79 af 00 36 a6 c6 cd 45 2e c1 88 12 44 b6 b0 01 |y..6...E....D...|"<<key<<QStringList{};
   QTest::newRow("an xxd row stays visible")<<"00000010: cbc5 c7c6 75eb 2000 fa90 888b 0427 7ae7 ....u..."<<key<<QStringList{};
   QTest::newRow("a Wireshark row read with misread groups stays visible")<<"@010 8d de 16 d5 9d 10 e7 2c 1d ec 35 Ob de df 49 67"<<key<<QStringList{};
   QTest::newRow("a hex dump row without its offset stays visible")<<"1f 1c 5a 6b dd ba bd e8 e3 98 7c e4 82 41 6f 9a ..Zk......|..Ao."<<key<<QStringList{};
   QTest::newRow("a GPG fingerprint stays visible")<<"5978 DD4D B993 16BF 6C5D 43D4 DF67 319C DA35 2C4E"<<key<<QStringList{};
   QTest::newRow("sha256sum output below its command stays visible")<<"$ sha256sum web-1 web-2 | "+h64+" web-1 | "+hexOf("t",64)+" web-2"<<key<<QStringList{};
   QTest::newRow("a digest before its file name stays visible")<<h64+" ubuntu-26.04-desktop-amd64.iso"<<key<<QStringList{};
   QTest::newRow("a ref line stays visible")<<h40+" refs/heads/main"<<key<<QStringList{};
   QTest::newRow("a hex run after the checksum rows is covered")<<"$ sha256sum web-1 | "+h64+" web-1 | $ openssl rand -hex 32 | "+hexOf("k",64)<<key<<QStringList{"key: "+hexOf("k",64)};
   QTest::newRow("a hex run before a word that is no file stays covered")<<h64+" production"<<key<<QStringList{"key: "+h64+" production"};
   QTest::newRow("a Sentry event ID stays visible")<<"Event ID: "+h32+" 2026-11-03T18:33:29.939Z"<<key<<QStringList{};
   QTest::newRow("a log line's request and trace IDs stay visible")<<"2026-11-18T14:59:59.196Z DEBUG req="+uuid+" trace_id="+h32<<key<<QStringList{};
   QTest::newRow("a JSON log's trace ID stays visible")<<"\"traceId\": \""+h32+"\","<<key<<QStringList{};
   QTest::newRow("an S3 request ID header stays visible")<<"x-amz-id-2: "+b76<<key<<QStringList{};
   QTest::newRow("a security token header stays covered")<<"x-amz-security-token: "+b76<<key<<QStringList{"key: x-amz-security-token: "+b76};
   QTest::newRow("a Gerrit Change-Id stays visible")<<"Change-Id: I"+h40<<key<<QStringList{};
   QTest::newRow("git's tree and parent lines stay visible")<<"tree "+h40+" | parent "+hexOf("p",40)<<key<<QStringList{};
   QTest::newRow("a boot ID stays visible")<<"Boot ID: "+h32<<key<<QStringList{};
   QTest::newRow("a secret ID stays covered")<<"Secret ID: "+h32<<key<<QStringList{"key: Secret ID: "+h32};
   // Fails closed: a public ID beside a word that looks like a secret of its own stays covered with it.
   QTest::newRow("a token after an ID stays covered")<<"Event ID: "+h32+" "+QString("gh")+"p_"+base64Of("g",36).replace('+','a').replace('/','b')<<key<<QStringList{"key: Event ID: "+h32+" gh"+QString("p_")+base64Of("g",36).replace('+','a').replace('/','b')};
   QTest::newRow("a WireGuard public key stays visible")<<"PublicKey = "+b44<<key<<QStringList{};
   QTest::newRow("a WireGuard private key stays covered")<<"PrivateKey = "+b44<<key<<QStringList{"key: PrivateKey = "+b44};
   QTest::newRow("a go.sum hash stays visible")<<"golang.org/x/text v0.14.0 h1:"+b44<<key<<QStringList{};
   QTest::newRow("a DKIM signature stays visible")<<"h=to:subject:message-id:date:from:mime-version; bh="+b44+"; | b="+base64Of("d",60)+" | "+base64Of("f",60)<<key<<QStringList{};
   QTest::newRow("a traceparent stays visible")<<"traceparent: 00-"+h32+"-"+hexOf("z",16)+"-01"<<key<<QStringList{};
   QTest::newRow("a misread integrity digest stays visible")<<"4 integrity shaS12-"+base64Of("i",86)+"=="<<key<<QStringList{};
   const auto text=QString::fromLatin1(QByteArray("Test for ready meeting score rose and the plan we made").toBase64());
   // Sol on #1954: nothing shows that a decoded sentence is public (a passphrase is a sentence too), so
   // base64 of text stays covered.
   QTest::newRow("base64 of plain text stays covered")<<"payload: "+text<<key<<QStringList{"key: payload: "+text};
   QTest::newRow("htop bars stay visible")<<"TLTTTT TTT T TTT T TTT T TTT T TTT T TTT 78 | SOIIIITILIITTEEETTEEEEEEEEEEEEEEEEE"<<key<<QStringList{};
   QTest::newRow("receipt leaders stay visible")<<"Croissant ccooecoocoocoocoocococooccooo 3.20"<<key<<QStringList{};
   QTest::newRow("laughter stays visible")<<"11 lol hahahahahahahahahahahahaha"<<key<<QStringList{};
   QTest::newRow("a binary mask stays visible")<<"mask = 0b11111111111111111111111100000000"<<key<<QStringList{};
   QTest::newRow("a type after a key's name stays visible")<<"pub api_key: Option<String>,"<<key<<QStringList{};
   QTest::newRow("reading a password from the environment stays visible")<<"let db_password = std::env::var(\"DB_PASSWORD\")?;"<<key<<QStringList{};
   QTest::newRow("a token count stays visible")<<"total_tokens: 12,450"<<key<<QStringList{};
   QTest::newRow("a receipt's AID stays visible")<<"AID A0000000031010"<<key<<QStringList{};
   // Recognition's misreads of the same rows (#1931 recognized words).
   QTest::newRow("a hex dump row with a misread offset and text column stays visible")<<"Q0O0bO 42 8a 37 b9 a7 b5 a2 di b7 da 3a 6b Ff8 54 04 F7 B.7.......:K.T.. US300000000000c"<<key<<QStringList{};
   QTest::newRow("a doubled x in an S3 header stays visible")<<"xX-amz-id-2: "+b76<<key<<QStringList{};
   QTest::newRow("a trace ID label read with an l stays visible")<<"\"tracelId\": \""+h32+"\","<<key<<QStringList{};
   QTest::newRow("md5sum read as mdSsum still names its rows")<<"$ mdSsum a.iso | "+h32+" a.iso"<<key<<QStringList{};
   QTest::newRow("container IDs below podman ps --no-trunc stay visible")<<"$ podman ps --no-trunc --format {{.ID}} | "+h64+" web-1"<<key<<QStringList{};
   QTest::newRow("a JSON checksum stays visible")<<"\"checksum\": \""+h64+"\","<<key<<QStringList{};
   QTest::newRow("a Ruby hash setting stays visible")<<"ENV['hash'] ||= '"+h64+"'"<<key<<QStringList{};
   // Sol on #1954.
   QTest::newRow("a URL password that reads as a type stays covered")<<"postgres://alice:bytes@db/app"<<key<<QStringList{"key: postgres://alice:bytes@db/app"};
   QTest::newRow("an environment read with a literal fallback stays covered")<<"let db_password = std::env::var(\"DB\").unwrap_or(\"Crane7Queue\");"<<key<<QStringList{"key: std::env::var(\"DB\").unwrap_or(\"Crane7Queue\");"};
   QTest::newRow("a token with thousands commas stays covered")<<"API_TOKEN=123,456,789"<<key<<QStringList{"key: API_TOKEN=123,456,789"};
   {const auto body=base64Of("g",36).replace('+','a').replace('/','b');
    QTest::newRow("a token split at its prefix after a public label stays covered")<<"PublicKey = gh"+QString("p_ ")+body<<key<<QStringList{"key: PublicKey = gh"+QString("p_ ")+body};}
   {const auto credential=QString::fromLatin1((QByteArray("DB_PASS")+QByteArray("WORD=correct horse battery staple")).toBase64());
    QTest::newRow("base64 of a credential stays covered")<<"payload: "+credential<<key<<QStringList{"key: "+credential};}
   QTest::newRow("an AWS key ID with a legal body split after its AK stays covered")<<"AK IAQ"+QString("234567234567K7Z")<<key<<QStringList{"key: AK IAQ234567234567K7Z"};
   QTest::newRow("a word that only starts like a mangled symbol stays covered")<<"in _ZN9BgqRCJC4uqcdgOHvIZSoPYCce9auIA2mEv"<<key<<QStringList{"key: in _ZN9BgqRCJC4uqcdgOHvIZSoPYCce9auIA2mEv"};
   QTest::newRow("a quoted value that reads as a type stays covered")<<"password=\"bytes\""<<key<<QStringList{"key: password=\"bytes\""};
   QTest::newRow("access tokens with thousands commas stay covered")<<"ACCESS_TOKENS=123,456,789"<<key<<QStringList{"key: ACCESS_TOKENS=123,456,789"};
   {const auto pin=QString::fromLatin1(QByteArray("PIN: 123456 for the front door and spare office").toBase64());
    QTest::newRow("base64 of a PIN stays covered")<<"payload: "+pin<<key<<QStringList{"key: "+pin};}
   QTest::newRow("an AWS key ID read with 0, 1 and 8 split after its AK stays covered")<<"AK IA0"+QString("C1K1Z0M8L1X1W0Y")<<key<<QStringList{"key: AK IA0C1K1Z0M8L1X1W0Y"};
   {const auto typed=QString("API_")+"KEY"+QString("=")+"Bytes";
    QTest::newRow("a type after an equals sign stays covered")<<typed<<key<<QStringList{"key: "+typed};}
   QTest::newRow("a quoted JSON value that reads as a type stays covered")<<"{\"role\":\"admin\",\"authorization\":\"Bytes\"}"<<key<<QStringList{"key: {\"role\":\"admin\",\"authorization\":\"Bytes\"}"};
   QTest::newRow("a receipt AID that reads as letters stays covered")<<"AID A0C1K1Z0M8L1X1W0Y"<<key<<QStringList{"key: AID A0C1K1Z0M8L1X1W0Y"};
   QTest::newRow("digest rows after a numbered command line stay visible")<<"0001 sha256sum web-one | 0002 "+h64+" web-one"<<key<<QStringList{};
   QTest::newRow("a bare hex row after named checksum rows stays covered")<<"$ sha256sum web-one | "+h64+" web-one | "+hexOf("k",64)<<key<<QStringList{"key: "+h64+" web-one "+hexOf("k",64)};
   QTest::newRow("a numbered hex row after an unnumbered command stays covered")<<"$ sha256sum web-one | 123 "+hexOf("k",64)<<key<<QStringList{"key: 123 "+hexOf("k",64)};
   QTest::newRow("a certificate label over no certificate stays covered")<<"client-certificate-data: "+base64Of("q",60)<<key<<QStringList{"key: client-certificate-data: "+base64Of("q",60)};
   QTest::newRow("an AWS key ID split after its AK stays covered")<<"AK IA"+QString("Z7Q4R2N9KT6HB3XW")<<key<<QStringList{"key: AK IAZ7Q4R2N9KT6HB3XW"};
   QTest::newRow("recovery codes beside a CloudFront ID stay covered")<<"eoc6s-2itl4 n7asb-p8uxz X-Amz-Cf-Id: "+base64Of("y",54)+"=="<<key<<QStringList{"key: eoc6s-2itl4 n7asb-p8uxz X-Amz-Cf-Id: "+base64Of("y",54)+"=="};
   QTest::newRow("a token in a run with an integrity digest stays covered")<<"+API_TOKEN="+hexOf("a",40)+" \"shaS12-"+base64Of("i",86)+"==\""<<key<<QStringList{"key: +API_TOKEN="+hexOf("a",40)+" \"shaS12-"+base64Of("i",86)+"==\""};
   QTest::newRow("an AWS key ID in one word stays covered")<<"ID A"+QString("KIA")+"Z7Q4R2N9KT6HB3XW"<<key<<QStringList{"key: ID A"+QString("KIA")+"Z7Q4R2N9KT6HB3XW"};}
  // #1971/#1972: interface words run together are no key: a market page's tabs after "ASIA", a drive's
  // model between its size and name, a video title, a kernel version. Prices, changes and percentages
  // are no phone.
  {const auto key=QStringList{"key"};
   QTest::newRow("a market page's tabs stay visible")<<"US ASIA EUR BONDS OIL GOLD FX CRYPTO PRE-MKT"<<key<<QStringList{};
   QTest::newRow("a drive's model beside its size stays visible")<<"STORAGE SSD 256 GB SanDisk SD8SB8U2 system"<<key<<QStringList{};
   QTest::newRow("a drive's part number after its maker stays visible")<<"STORAGE NVMe SSD 512 GB SKHynix HFS512GD9TNI-L2B0B"<<key<<QStringList{};
   QTest::newRow("a drive's maker and part number read as one word stay visible")<<"STORAGE NVMe SSD 512 GB SKHynix_HFS512GD9TNI-L2BOB"<<key<<QStringList{};
   QTest::newRow("two drive models on a row stay visible")<<"STORAGE NVMe SSD 512 GB SSDPEMKF512G8 NVMe INTEL 512GB system"<<key<<QStringList{};
   QTest::newRow("a video title stays visible")<<"3} The Abandoned HOME ALONE House - 90s Time Capsule Full"<<key<<QStringList{};
   QTest::newRow("a kernel version stays visible")<<"Dell Precision 5540 · Fedora Linux 45 (KDE Plasma Desktop Edition) · 7.3.3-300.fc45.x86_64"<<key<<QStringList{};
   QTest::newRow("a Debian kernel version stays visible")<<"Debian GNU/Linux 13 (trixie) · 6.12.107+deb13-amd64"<<key<<QStringList{};
   QTest::newRow("a temporary AWS key ID split after its prefix stays covered")<<"AS"+QString("IA Z7Q4R2N9KT6HB3XW")<<key<<QStringList{"key: AS"+QString("IA Z7Q4R2N9KT6HB3XW")};
   QTest::newRow("a temporary AWS key ID of letters in one word stays covered")<<"AS"+QString("IAQWERTYUIOPASDFGH")<<key<<QStringList{"key: AS"+QString("IAQWERTYUIOPASDFGH")};
   // Sol on #1973: random letters split from a token don't read as words.
   QTest::newRow("a base64 key split into word-shaped parts stays covered")<<"CupHsmkc ORgiidsm YU3sGT7a zc9m1AoX"<<key<<QStringList{"key: CupHsmkc ORgiidsm YU3sGT7a zc9m1AoX"};
   QTest::newRow("a temporary AWS key ID of letters split in its body stays covered")<<"AS"+QString("IA QZKRMNXW LTHCVBPS")<<key<<QStringList{"key: AS"+QString("IA QZKRMNXW LTHCVBPS")};
   QTest::newRow("an AWS key ID of letters split after its AK and in its body stays covered")<<"AK"+QString(" IAQZKRMNXW LTHCVBPS")<<key<<QStringList{"key: AK"+QString(" IAQZKRMNXW LTHCVBPS")};
   QTest::newRow("a base64 key in three parts that start like words stays covered")<<"352NQ IoymaJjs zHcy2d4mUuBo2CgIh54"<<key<<QStringList{"key: 352NQ IoymaJjs zHcy2d4mUuBo2CgIh54"};
   QTest::newRow("a temporary AWS key ID of two word-like parts stays covered")<<"AS"+QString("IA QAVOCENY BUKEDORA")<<key<<QStringList{"key: AS"+QString("IA QAVOCENY BUKEDORA")};
   // #1931 fuzz on #1973: a Stripe key whose body has no digit, after its line number, stays covered.
   QTest::newRow("a secret's assignment after a line number stays covered")<<"2 STRIPE_SECRET_KEY=sk_"+QString("live_eASUMNVdlA")<<key<<QStringList{"key: 2 STRIPE_SECRET_KEY=sk_"+QString("live_eASUMNVdlA")};
   const auto b=base64Of("w",44);
   QTest::newRow("a base64 key split in three stays covered")<<"secret "+b.left(15)+" "+b.mid(15,14)+" "+b.mid(29)<<key<<QStringList{"key: secret "+b.left(15)+" "+b.mid(15,14)+" "+b.mid(29)};
   QTest::newRow("a base64 key between ordinary words stays covered")<<"The new "+b+" House"<<key<<QStringList{"key: The new "+b+" House"};
   QTest::newRow("a market strip is no phone")<<"DJIA 49,672.53 +1,525.20 +3.17%"<<all<<QStringList{};
   QTest::newRow("a market strip's changes are no phone")<<"NASDAQ 100 26,763.517 +1,734.535 +6.93% | RUSS 2K* 2,658.924 +77.135 +2.99%"<<all<<QStringList{};
   QTest::newRow("a change read without its dot is no phone")<<"A +77135 +2.99% | A +1,517.467 +6.71%"<<all<<QStringList{};
   QTest::newRow("phones beside a market strip stay phones")<<"+1,525.20 +3.17% +1 555 123 4567 | +1 (555) 123-4567 +44 20 7946 0958"<<QStringList{"phone"}<<QStringList{"phone: +1 555 123 4567","phone: +1 (555) 123-4567","phone: +44 20 7946 0958"};}
 }
 // #2877: a label left out of a number's first group doesn't change how wide its letters are taken to be, so the number
 // still stops at a column gap, and a label's taller letters don't cut it off from its number.
 void aLabelInAPhonesWordKeepsItsColumns() {
  const QList<RecognizedWord> row{{"123",QRect(0,10,24,14),90,0},{"456",QRect(32,10,24,14),90,0},{"Contact020",QRect(106,10,80,14),90,0},{"7946",QRect(194,10,32,14),90,0},{"0958",QRect(234,10,32,14),90,0},
   {"Ref020",QRect(0,40,48,16),90,1},{"7946",QRect(56,44,32,12),90,1},{"0958",QRect(96,44,32,12),90,1}};
  QCOMPARE(found(row,all),(QStringList{"phone: Contact020 7946 0958","phone: Ref020 7946 0958"}));
 }
 // #1940 (#1931 fuzz group 9): in tiled windows a hash word in one pane names no digest in another on
 // the same row: "commit <sha>" on the left leaves a hex secret on the right covered, while its own sha
 // stays visible.
 void aHashWordInAnotherPaneIsNoLabel() {
  const auto hex=hexOf("k",64),sha=hexOf("c",40);
  QList<RecognizedWord> row{{"commit",QRect(0,0,48,20),90,0},{sha,QRect(56,0,320,20),90,0},{hex,QRect(1000,0,512,20),90,0}};
  QCOMPARE(found(row,QStringList{"key"}),QStringList{"key: "+hex});
  // A secret word anywhere on the row still keeps every run covered.
  row.append({"token",QRect(1600,0,40,20),90,0});
  QCOMPARE(found(row,QStringList{"key"}),(QStringList{"key: commit "+sha,"key: "+hex}));
  // A checksum command in the right pane names the digest rows below it in that pane only (Sol on #1954):
  // a hex secret below in the left pane stays covered, the right pane's digest stays visible.
  const auto digest=hexOf("d",64),secret=hexOf("s",64);
  QList<RecognizedWord> panes{{"$",QRect(0,0,8,20),90,0},{"ls",QRect(16,0,16,20),90,0},{"$",QRect(1000,0,8,20),90,0},{"sha256sum",QRect(1016,0,72,20),90,0},{"a.iso",QRect(1096,0,40,20),90,0},
                              {secret,QRect(0,30,512,20),90,1},{digest,QRect(1000,30,512,20),90,1},{"a.iso",QRect(1520,30,40,20),90,1}};
  QCOMPARE(found(panes,QStringList{"key"}),QStringList{"key: "+secret});
  // ...and a git command in the other pane anchors nothing for it.
  QList<RecognizedWord> gitPanes{{"$",QRect(0,0,8,20),90,0},{"git",QRect(16,0,24,20),90,0},{"status",QRect(48,0,48,20),90,0},{"$",QRect(1000,0,8,20),90,0},{"sha256sum",QRect(1016,0,72,20),90,0},{"web-one",QRect(1096,0,56,20),90,0},
                                 {secret,QRect(0,30,512,20),90,1},{digest,QRect(1000,30,512,20),90,1},{"web-one",QRect(1520,30,56,20),90,1}};
  QCOMPARE(found(gitPanes,QStringList{"key"}),QStringList{"key: "+secret});
  // A file name in the pane beside a hex run is no evidence that the run is a digest (Sol on #1955).
  QList<RecognizedWord> named{{secret,QRect(0,0,512,20),90,0},{"ubuntu-26.04-desktop-amd64.iso",QRect(1000,0,240,20),90,0}};
  QCOMPARE(found(named,QStringList{"key"}),QStringList{"key: "+secret});
  // An assignment anywhere on a digest row, however far, ends the rows: the hex before it stays covered.
  QList<RecognizedWord> tabbed{{"$",QRect(0,0,8,20),90,0},{"sha256sum",QRect(16,0,72,20),90,0},{"web-one",QRect(96,0,56,20),90,0},
                               {secret,QRect(0,30,512,20),90,1},{"API_KEY=prod",QRect(900,30,96,20),90,1}};
  QVERIFY(found(tabbed,QStringList{"key"}).join(' ').contains(secret));
 }
 // #2084: hashes in sha256sum and git log output as recognition misreads them, on real screens (#2076's
 // sweep). Each row is laid out by its characters, 8 px each, so two spaces are a gap of two. A digest
 // stays visible however recognition split or misread it and its file name; a hex run that only looks
 // like one stays covered.
 void misreadHashListings_data() {
  QTest::addColumn<QStringList>("rows");
  QTest::addColumn<QStringList>("expected");
  const auto h64=hexOf("s",64),g64=hexOf("t",64),k64=hexOf("k",64),h40=hexOf("c",40),k40=hexOf("q",40);
  // A misread digest: £ for f, l for 1, a doubled "Ff", as #2084's examples show. A "^" splits a word
  // where recognition did, with less than a space between the pieces.
  auto misread=[](QString hex){hex.replace(0,1,"£");hex.replace(QChar('1'),QChar('l'));return hex.left(30)+"Ff"+hex.mid(31);};
  QTest::newRow("a SHA-256 split after 42 characters before its file name")<<QStringList{h64.left(42)+"^"+h64.mid(42)+"  Screen-Capture-2026-10-26-00-49-08.png"}<<QStringList{};
  QTest::newRow("a SHA-256 split after 32 characters")<<QStringList{h64.left(32)+"^"+h64.mid(32)+"  backup-2026-10-27-0402.tar.gz"}<<QStringList{};
  QTest::newRow("a misread SHA-256 split in three")<<QStringList{misread(h64).left(18)+"^"+misread(h64).mid(18,2)+"^"+misread(h64).mid(20)+"  dump_09-11-2026_06-37.sql.gz"}<<QStringList{};
  QTest::newRow("a file name with spaces")<<QStringList{h64+"  Screenshot From 2026-11-10 01-21-08.png"}<<QStringList{};
  QTest::newRow("a file name read without its underscores")<<QStringList{h64+"  IMG 20261019 074707.jpg"}<<QStringList{};
  QTest::newRow("an extension split off at its dot")<<QStringList{h64+"  IMG_20261117_082356. jpg"}<<QStringList{};
  QTest::newRow("an extension split in two")<<QStringList{h64+"  IMG_20261102_071115. j pg"}<<QStringList{};
  QTest::newRow("sha256sum's binary mark read as a word")<<QStringList{h64+" = backup-2026-11-07-1512.tar.gz",g64+" | invoice-INV-2026-75511.pdf"}<<QStringList{};
  QTest::newRow("sha256sum's binary mark read stuck to the name")<<QStringList{h64+" ~=dump_09-11-2026_06-37.sql.gz"}<<QStringList{};
  QTest::newRow("a listing row with a name recognition broke, between two others")<<QStringList{h64+"  Capture-2026-10-17-07-34-31.png",g64+"  Sc reen-Capture-2026-10-26-00-49-08 -png",hexOf("u",64)+"  Text-2026-10-24-17-03-03.txt"}<<QStringList{};
  QTest::newRow("a listing row above one whose digest is garbled")<<QStringList{h64+"  scan_20261121205104.pdf","ececn eee "+g64.mid(28)+"  scan_20261124162004.pdf"}<<QStringList{"key: eee "+g64.mid(28)+" scan_20261124162004.pdf"};
  // A git log row next to another of its form.
  const auto logRow=[&](const char* seed){const auto h=hexOf(seed,40);return h.left(7)+" "+h+" 2026-10-02 13:00:00 -0500 release";};
  QTest::newRow("git log's abbreviated and full hashes")<<QStringList{h40.left(7)+" "+h40+" 2026-10-10 18:00:00 -0500 release 26.1010.6999",logRow("g1")}<<QStringList{};
  QTest::newRow("git log's full hash misread and split")<<QStringList{logRow("g1"),h40.left(7)+" "+misread(h40).left(29)+"^"+misread(h40).mid(29)+" 2026-10-08 00:00:00 -0500 release"}<<QStringList{};
  QTest::newRow("git log's hashes with c read as a copyright sign and a cent sign")<<QStringList{logRow("g1"),"©"+h40.mid(1,6)+" ¢"+h40+" 2026-10-18 01:00:00 -0500 release"}<<QStringList{};
  QTest::newRow("git log's abbreviated hash with its first character lost")<<QStringList{logRow("g1"),h40.mid(1,6)+" "+h40+" 2026-10-01 21:00:00 -0500 release"}<<QStringList{};
  QTest::newRow("a lockfile's sha256 label read stuck to its value")<<QStringList{"openssl 6.14.38 sha256lJ"+h64,"zstd 2.2.31 sha25elf"+g64}<<QStringList{};
  QTest::newRow("ps start times are no hex")<<QStringList{"625799 625287 Sat Oct 24 01:26:36 2026 32-17:53:36 75044 /usr/bin/nemo-desktop","625806 625287 Sat Oct 24 01:26:36 2026 32-17:53:36 5912 /usr/libexec/geoclue-2.0/demos/agent"}<<QStringList{};
  // Fails closed: a hex run that only looks like a listing's row stays covered.
  QTest::newRow("a hex run before words with no digit stays covered")<<QStringList{k64+"  copied for deploy.sh"}<<QStringList{"key: "+k64+" copied for"};
  QTest::newRow("a hex run before a name that names a token stays covered")<<QStringList{k64+"  token 2026 deploy.sh"}<<QStringList{"key: "+k64+" token 2026"};
  QTest::newRow("a hex run a single space before a spaced name stays covered")<<QStringList{k64+" copied 2026 notes.txt"}<<QStringList{"key: "+k64+" copied 2026 notes.txt"};
  QTest::newRow("a hex run before a token-like word in a name stays covered")<<QStringList{k64+"  backup a1b2c3d4e5 f.txt"}<<QStringList{"key: "+k64+" backup a1b2c3d4e5 f.txt"};
  QTest::newRow("a hex row with an assignment below a listing row stays covered")<<QStringList{h64+"  Capture-2026-10-17-07-34-31.png",k64+"  API_KEY=prod"}<<QStringList{"key: "+k64+" API_KEY=prod"};
  QTest::newRow("a hex row naming a secret below a listing row stays covered")<<QStringList{h64+"  Capture-2026-10-17-07-34-31.png",k64+"  my secret"}<<QStringList{"key: "+k64+" my secret"};
  QTest::newRow("a hex row before a plain word below a listing row stays covered")<<QStringList{h64+"  Capture-2026-10-17-07-34-31.png",k64+"  production"}<<QStringList{"key: "+k64+" production"};
  QTest::newRow("git log's hashes on a row naming a token stay covered")<<QStringList{k40.left(7)+" "+k40+" rotate token"}<<QStringList{"key: "+k40.left(7)+" "+k40+" rotate token"};
  QTest::newRow("a bare hex row below a listing row stays covered")<<QStringList{h64+"  Capture-2026-10-17-07-34-31.png",k64}<<QStringList{"key: "+k64};
  QTest::newRow("a hex run after a short hex word that is not its start stays covered")<<QStringList{"abc1234 "+k40+" 2026-10-10 18:00:00"}<<QStringList{"key: abc1234 "+k40+" 2026-10-10 18:00:00"};
  QTest::newRow("a 32-character hex run after its own start stays covered")<<QStringList{k64.left(7)+" "+k64.left(32)+" 2026-10-10"}<<QStringList{"key: "+k64.left(7)+" "+k64.left(32)+" 2026-10-10"};
  QTest::newRow("a hex run beside a clock time stays covered")<<QStringList{"12:00:01 "+k40}<<QStringList{"key: 12:00:01 "+k40};
  // Sol on #2090.
  QTest::newRow("a hex row with a date below a listing row stays covered")<<QStringList{h64+"  Capture-2026-10-17-07-34-31.png",k64+"  CREATED 2026-01-01"}<<QStringList{"key: "+k64+" CREATED 2026-01-01"};
  QTest::newRow("a hex row with a dated sentence below a listing row stays covered")<<QStringList{h64+"  Capture-2026-10-17-07-34-31.png",k64+"  CREATED 2026-01-01."}<<QStringList{"key: "+k64+" CREATED 2026-01-01."};
  QTest::newRow("a hex row with a date and a short word below a listing row stays covered")<<QStringList{h64+"  Capture-2026-10-17-07-34-31.png",k64+"  rotated 2026-01-01-utc"}<<QStringList{"key: "+k64+" rotated 2026-01-01-utc"};
  QTest::newRow("a hex row with a date, a dash and an extension word below a listing row stays covered")<<QStringList{h64+"  Capture-2026-10-17-07-34-31.png",k64+"  rotated 2026-01-01 - log"}<<QStringList{"key: "+k64+" rotated 2026-01-01 - log"};
  QTest::newRow("a hex row with a dated log message and a time zone below a listing row stays covered")<<QStringList{h64+"  Capture-2026-10-17-07-34-31.png",k64+"  rotated 2026-01-01-utc - log"}<<QStringList{"key: "+k64+" rotated 2026-01-01-utc - log"};
  QTest::newRow("a hex secret split around Feb and a clock-shaped piece stays covered")<<QStringList{k64.left(20)+" Feb 12:34:56 "+k64.mid(20,20)}<<QStringList{"key: "+k64.left(20)+" Feb 12:34:56 "+k64.mid(20,20)};
  QTest::newRow("a hex secret split around Dec and a clock-shaped piece stays covered")<<QStringList{k64.left(20)+" Dec 12:34:56 "+k64.mid(20,20)}<<QStringList{"key: "+k64.left(20)+" Dec 12:34:56 "+k64.mid(20,20)};
  QTest::newRow("a hex secret split around year- and clock-shaped pieces stays covered")<<QStringList{k64.left(20)+" 2026 12:34:56 "+k64.mid(20,20)}<<QStringList{"key: "+k64.left(20)+" 2026 12:34:56 "+k64.mid(20,20)};
  QTest::newRow("a misread sha256 label after an acronym's secret word stays covered")<<QStringList{"APISecret copied from sha256l"+k64}<<QStringList{"key: APISecret copied from sha256l"+k64};
  QTest::newRow("a hex secret split around a clock-shaped piece stays covered")<<QStringList{k64.left(28)+" 12:34:56 "+k64.mid(28,28)}<<QStringList{"key: "+k64.left(28)+" 12:34:56 "+k64.mid(28,28)};
  QTest::newRow("a hex secret a space before a digest stays covered")<<QStringList{k64.left(32)+" "+h64.left(32)+"  ubuntu.iso"}<<QStringList{"key: "+k64.left(32)+" "+h64.left(32)+" ubuntu.iso"};
  QTest::newRow("a hex secret after a glued sha256 label's digest stays covered")<<QStringList{"sha256lJ"+h64+" "+k64}<<QStringList{"key: sha256lJ"+h64+" "+k64};
  QTest::newRow("a hex secret with a clock-shaped misread inside stays covered")<<QStringList{k40.left(10)+"12:34"+k40.mid(15)}<<QStringList{"key: "+k40.left(10)+"12:34"+k40.mid(15)};
  QTest::newRow("a lone abbreviated and full hash stays covered")<<QStringList{k40.left(7)+" "+k40+" 2026-10-10"}<<QStringList{"key: "+k40.left(7)+" "+k40+" 2026-10-10"};
  QTest::newRow("a hex value after a bearer scheme and a misread sha256 label stays covered")<<QStringList{"Authorization: Bearer sha256l"+k64}<<QStringList{"key: Authorization: Bearer sha256l"+k64};
  QTest::newRow("a misread sha256 label after a key word stays covered")<<QStringList{"Your key is sha256l"+k64}<<QStringList{"key: key is sha256l"+k64};
  QTest::newRow("a misread sha256 label beside a secret's name stays covered")<<QStringList{"SECRET=sha2S6l"+k64}<<QStringList{"key: SECRET=sha2S6l"+k64};
 }
 void misreadHashListings() {
  QFETCH(QStringList,rows);QFETCH(QStringList,expected);
  QList<RecognizedWord> page;
  for(int r=0;r<rows.size();++r){
   const auto& row=rows.at(r);int splits=0;
   for(qsizetype at=0;at<row.size();){
    if(row.at(at)==' '){++at;continue;}
    if(row.at(at)=='^'){++at;++splits;continue;}
    qsizetype end=at;while(end<row.size()&&row.at(end)!=' '&&row.at(end)!='^')++end;
    page.append({row.mid(at,end-at),QRect(int(at-splits)*8,r*18,int(end-at)*8,14),90,r});at=end;
   }
  }
  QCOMPARE(found(page,QStringList{"key","card"}),expected);
 }
 // #2084: a stray piece boxed inside the one before it ("fF" read over a digest's middle) breaks no digest.
 void aStrayPieceBreaksNoDigest() {
  const auto h64=hexOf("s",64);
  QList<RecognizedWord> stray{{h64.left(27),QRect(3,0,253,14),90,0},{"fF",QRect(219,0,7,14),90,0},{h64.mid(29),QRect(259,0,255,14),90,0},{"VID_20261026_201759.mp4",QRect(529,0,185,14),90,0}};
  QCOMPARE(found(stray,QStringList{"key"}),QStringList{});
 }
 // #2084 (Sol on #2090): hiding a public digest from the key rule hides no card: a card glued to a hex
 // field is still a card when cards alone are asked for, at a digest's length too.
 void cardsInsideHexWords() {
  const auto glued=QStringLiteral("4111111111111111")+hexOf("z",30);
  QList<RecognizedWord> card{{glued,QRect(0,0,int(glued.size())*8,14),90,0}};
  QCOMPARE(found(card,QStringList{"card"}),QStringList{"card: "+glued});
  const auto sized=QStringLiteral("4111111111111111")+hexOf("z",16);
  QList<RecognizedWord> listed{{sized,QRect(0,0,int(sized.size())*8,14),90,0},{"refs/tags/v1.4.2",QRect(int(sized.size())*8+16,0,128,14),90,0}};
  QCOMPARE(found(listed,QStringList{"card"}),QStringList{"card: "+sized});
 }
 // #3328: Tesseract reads AKIA as AKTA and cuts the key ID into words that stand closer than words do.
 void misreadKeyIdInPieces() {
  const auto read=[](const QStringList& words,int gap){QList<RecognizedWord> row;int x=12;for(const auto& word:words){const int width=int(word.size())*8;row.append({word,QRect(x,20,width,19),40,0});x+=width+gap;}return found(row,{"key"});};
  const QStringList two{QString("AK")+"TAQ7XWM2K","D9RTP4VBN"},four{QString("AK")+"T","AYOHJ","S5T","64BKIUAMX"};
  for(const auto& pieces:{two,four})QCOMPARE(read(pieces,3),QStringList{"key: "+pieces.join(' ')});
  // A space apart they are words, and so are pieces that make no key ID's length or are all words and numbers.
  QCOMPARE(read(two,12),QStringList{});
  QCOMPARE(read({two.first(),"D9RTP4V"},3),QStringList{});
  QCOMPARE(read({QString("AK")+"TA","14B","2026","PLANERING"},3),QStringList{});
  QCOMPARE(read({QString("AK")+"TASX","OCHREGLR","VIDKOP"},3),QStringList{});
  QCOMPARE(read({QString("AK")+"TASXBRQP","KTVNWPMSLX"},3),QStringList{});
  QCOMPARE(read({QString("AK")+QStringLiteral("TA\u015e"),"2026","PLANERINGEN"},3),QStringList{});
  // Neon on #3467: punctuation around it, one last character on its own, the longer misreadings, and a public label before it.
  const QStringList quoted{"\""+two.first(),two.last()+"\","},tail{QString("AK")+"TAQZXWMNKDRTPYVBC","7"},longer{QString("AK")+"TIAQ7XWM2K","D9RTP4VBN"},swapped{QString("AK")+"ITAQ7XWM2K","D9RTP4VBN"};
  for(const auto& pieces:{quoted,tail,longer,swapped})QCOMPARE(read(pieces,3),QStringList{"key: "+pieces.join(' ')});
  const QList<RecognizedWord> labelled{{"PublicKey:",QRect(12,20,80,19),90,0},{two.first(),QRect(100,20,88,19),40,0},{two.last(),QRect(191,20,72,19),40,0}};
  QCOMPARE(found(labelled,{"key"}),QStringList{"key: PublicKey: "+two.join(' ')});
 }
 // #1940: a value of no fixed length (a DKIM signature, a kubeconfig certificate) runs on only over rows
 // a wrap leaves, each reaching the right edge: a key's row after the certificate's short last row is
 // not the certificate's.
 void aPublicValueRunsOnOnlyOverWrappedRows() {
  const auto signature="b="+base64Of("c",60),tail=base64Of("t",20),key=base64Of("p",60);
  QList<RecognizedWord> rows{{"DKIM-Signature:",QRect(0,0,120,20),90,0},{"v=1;",QRect(128,0,32,20),90,0},{signature,QRect(0,30,496,20),90,1},
                             {tail,QRect(0,60,160,20),90,2},{key,QRect(0,90,480,20),90,3}};
  QCOMPARE(found(rows,QStringList{"key"}),QStringList{"key: "+key});
 }
 void categoriesMatchTheirShapes() {
  QFETCH(QString,page);QFETCH(QStringList,categories);QFETCH(QStringList,expected);
  QCOMPARE(found(words(page),categories),expected);
 }
 // #3339: without a digit, the beginning "gpat-" counts only where recognition wasn't sure: it reads a 5 as an S.
 void gitLabTokenWithoutADigit() {
  const auto read=[](int confidence){return found({{"gp",QRect(0,20,16,13),90,0},{"at-QwmesU",QRect(18,20,57,13),confidence,0},{"vyKtj",QRect(77,20,27,13),confidence,0},{"MSPmfMbvWr",QRect(106,20,77,13),confidence,0}},{"key"});};
  QCOMPARE(read(40),QStringList{"key: gp at-QwmesU vyKtj MSPmfMbvWr"});
  QCOMPARE(read(0),QStringList{"key: gp at-QwmesU vyKtj MSPmfMbvWr"});
  QCOMPARE(read(95),QStringList{});
 }
 // #2825: tokens whose beginning or a piece is misread, as the text engines read them in small type.
 void tokensWithAMisreadPart() {
  const auto body=QStringLiteral("7hWqRt2LmXc9VbKd4sPzQw8E"),numbers=QStringLiteral("-273037604876-069796823830-")+body;
  const auto one=[&](const QString& text){return found(words("see "+text),{"key"});};
  // The l of "live" lost or read twice; "a", "αx" or a second "o" in a Slack token, its last x as r or t, a word joined to it.
  for(const auto* head:{"_ive_","_lLive_"})QCOMPARE(one(QString("sk")+head+body),QStringList{"key: sk"+QString(head)+body});
  for(const auto& head:{QString("xa")+"xb",QString("x\u03b1")+"xb",QString("xa")+"rb",QString("xo")+"0xb",QString("usex")+"oxb"})QCOMPARE(one(head+numbers),QStringList{"key: "+head+numbers});
  // A slash right after the beginning, and a dot in an AWS key ID.
  QCOMPARE(one(QString("gl")+"pat-/"+body.first(19)),QStringList{"key: "+QString("gl")+"pat-/"+body.first(19)});
  QCOMPARE(one(QString("AK")+"IA.JFE3MJA2BDBFDONL"),QStringList{"key: "+QString("AK")+"IA.JFE3MJA2BDBFDONL"});
  // A word joined to it, its separator lost, a dot in a Stripe key.
  for(const auto& text:{QString("token")+"gl"+"pat-"+body.first(20),QString("gl")+"pat"+body.first(20),"GITLAB="+QString("gl")+"pat"+body.first(20),QString("sk")+"_live_7hWqRt2.LmXc9VbKd4sPzQw8E"})QCOMPARE(one(text),QStringList{"key: "+text});
  // Ordinary words with the same beginnings.
  for(const auto& text:QStringList{"skive_leather_2026Edition","task_ive_been_putting_off2026","xaxb-2026-report-Draft","glpatInstallationGuide2026",QString("tokengl")+"pat-installation-guide-2026","AKIA.EXAMPLE.COM","AKIA.2026","AKIA.0000000000000000","AKIA.11111111111111AB","ASIA.2026-annual-plan",QString("sk")+"_live_test. Otherwise nothing 2026",QString("sk")+"_live_XXXX. Something"})QCOMPARE(one(text),QStringList{});
  // Pieces of a begun key with more misread characters than another word may have, and a hole as wide as what it lacks.
  const auto at=[](const QString& text,int x,int width){return RecognizedWord{text,QRect(x,20,width,15),30,0};};
  const auto texts=[](const QList<RecognizedWord>& row){QStringList out;for(const auto& word:row)out.append(word.text);return QStringList{"key: "+out.join(' ')};};
  const QList<RecognizedWord> github{at(QString("gh")+"p_1dPQvA14zCGAMn",12,142),at("MpodWP2j]",156,55),at("rZQ71LPR@uUj\u00ae",214,87)},aws{at(QString("AK")+"IAJ3PO3R",12,71),at("33]V5C4H]",85,60),at("7",147,7)},
   hole{at(QString("gh")+"p_1BJrJOX7zsrN",56,106),at("enNMiTynZzl",163,78),at("ERMRCteMgc9",280,82)};
  for(const auto& row:{github,aws,hole})QCOMPARE(found(row,{"key"}),texts(row));
  // The letters of the beginning itself don't make a key begin: a short example and the next column's cell.
  QCOMPARE(found({at(QString("sk")+"_live_XXXX",12,100),at("98765A",180,50)},{"key"}),QStringList{});
  // A key ID with a dot in its middle, before a word whose capital could go on with it.
  const auto dotted=QString("AK")+"IAJFE3.MJA2BDBFDONL";
  for(const auto& next:QStringList{"Active","last"})QCOMPARE(found({at(dotted,12,200),at(next,220,50)},{"key"}),QStringList{"key: "+dotted});
  // Not a word longer than what the key still lacks.
  auto beside=hole;beside.append(at("Kx7@Qp9]",366,60));
  QCOMPARE(found(beside,{"key"}),texts(hole));
  // #2825: tall x-height monospace fonts (JetBrains Mono, Fira Code, Cascadia, Hack, Noto, Source Code Pro, Meslo)
  // read xoxb as X0XD/XOXD/XOXbD/xX0XbD/X0Oxb, hyphens as em-dashes, api03 as ap103/api103/apid3/apid03, glpat as
  // alpat/aLpat, and AIza as Alza/AlIza.
  for(const auto& head:{QString("X0")+"XD",QString("XO")+"XD",QString("XO")+"XbD",QString("xX0")+"XbD",QString("X0")+"Oxb"})
   QCOMPARE(one(head+numbers),QStringList{"key: "+head+numbers});
  QCOMPARE(found({at(QString("X0")+"XD-345589635324",13,658),at("-",217,10),at("253003651768",232,138),at("-"+body,375,296)},{"key"}),
   QStringList{"key: X0XD-345589635324 - 253003651768 -"+body});
  for(const auto& text:{
   QString("sk")+"-ant-ap103-"+body,
   QString("sk")+"-ant-api103-"+body,
   QString("sk")+"-ant-apid3-"+body,
   QString("sk")+"-ant-apid03-"+body,
   QString("sk")+"-ant-\u2014api03-"+body,
   QString("sk")+"\u2014ant\u2014ap103-"+body,
   QString("sk")+"\u2014proj\u2014SKV8\u00ae@x"+body,
   QString("al")+"pat-"+body.first(20),
   QString("aL")+"pat\u2014-"+body.first(20),
   QString("Al")+"za"+body+"9kLm2Vx7Tz4",
   QString("AlI")+"za"+body+"9kLm2Vx7Tz4",
  })QCOMPARE(one(text),QStringList{"key: "+text});
  // Split sk-proj before a dotted-zero misread piece (-usOm@7wx@WC), and split AKTA with +1 extra OCR character.
  const QList<RecognizedWord> splitOpenAi{at(QString("sk")+"-proj",21,52),at("-usOm@7wx@WC",77,90),at("1aTNUP40LTO7uccQ216aSX451v9I8L2at3Y9E",169,287)};
  QCOMPARE(found(splitOpenAi,{"key"}),texts(splitOpenAi));
  const QList<RecognizedWord> splitAktaLong{at(QString("AK")+"T",20,21),at("AKADDA6CN",42,64),at("7NVUU6BR2",107,57)};
  QCOMPARE(found(splitAktaLong,{"key"}),texts(splitAktaLong));
  // Guards: ordinary words, em-dash prose, non-random Alza prose (English & Spanish), table labels past a sk-proj key, and dash noise after a JWT stay readable.
  for(const auto& text:QStringList{
   "XOXD-2026-report-Draft",
   "alpat-installation-guide-2026",
   "alpat"+body.first(20),
   "AlzaAbcdefghijklmnopqrstuvwxyzABCDEFG",
   "something\u2014else\u2014entirely",
  })QCOMPARE(one(text),QStringList{});
  QCOMPARE(found(words("Alza Corporation reported 2023 earnings and strong growth"),{"key"}),QStringList{});
  QCOMPARE(found(words("Alza del 15% en los precios de la gasolina esta semana"),{"key"}),QStringList{});
  // An em-dash misread inside a non-dashed prefix body (AKIA) still matches through the default bodies view.
  const auto dashInAws=QString("AK")+"IAJFE3\u2014MJA2BDBFDONL";
  QCOMPARE(one(dashInAws),QStringList{"key: "+dashInAws});
  const auto skFull=QString("sk")+"-proj-uPDvzHh1mA9vNhLx3_q48loDnz8hRBiDSNyBe2rGuhyeUaAGn1NLFlz-";
  QCOMPARE(found({at(skFull,10,420),at("S3",520,20),at("URI",548,28)},{"key"}),QStringList{"key: "+skFull});
  const auto jwt=QString("eyJ")+"hbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.eyJzdWIiOiIxMjM0NTY3ODkwIn0.xgu_7r14tel";
  QCOMPARE(found({at(jwt,10,480),at("=\u2014\u2014-\u2014\u2014\u2014",496,60)},{"key"}),QStringList{"key: "+jwt});
 }
 // Neon on #3000: a number in a short sentence. The row right under the heading is covered as well, as a label's value is (#2994).
 void recoveryCodesAfterASentenceWithANumber() {
  for(const auto* text:{"Keep these 10 codes | in a safe place.","Use a 2FA code | if you lose your phone.","You have 8 unused | recovery codes left."})
   QCOMPARE(found(words(QString("Recovery codes | ")+text+" | e2qz-swey 7r2p-b93p | 65kq-hsww 5k4g-6pfz"),QStringList{"key"}).mid(1),(QStringList{"key: e2qz-swey 7r2p-b93p","key: 65kq-hsww 5k4g-6pfz"}));
 }
 // Neon on #3000: a table's head has wide gaps between its columns, a sentence has none.
 void aTableAfterARecoverySentence() {
  auto out=words("Recovery codes | You have used all of your codes.");int line=out.last().line;
  const auto row=[&](const QList<QPair<QString,int>>& row){++line;for(const auto& [text,x]:row)out.append({text,QRect(x,line*30,int(text.size())*8,20),90,line});};
  row({{"Part",0},{"number",40},{"Serial",176},{"number",232}});
  for(const auto* text:{"SKU-4821","SKU-9034","SKU-7720"})row({{text,0},{"Adapter",176}});
  QCOMPARE(found(out,QStringList{"key"}),QStringList{});
 }
 // #1941: a value a column away from its label, in a form's or router's row, and a value under its label
 // (a password manager's field). A tiled window's word beside a label is not its value.
 void labelledValuesBesideAndBelow() {
  const auto pw=QString("tuna salad ")+"77",strong=QString("Sum")+"mer"+"2024!";
  const auto placed=[](const QList<QPair<QString,int>>& row,int line){QList<RecognizedWord> out;for(const auto& [text,x]:row)out.append({text,QRect(x,line*40,int(text.size())*8,20),90,line});return out;};
  QCOMPARE(found(placed({{"Password",24},{"tuna",280},{"salad",320},{"77",368}},0),QStringList{"key"}),QStringList{"key: "+pw});
  const auto lantern=QString("orchard-")+"lantern-"+"42";
  QCOMPARE(found(placed({{"WPA",24},{QString("Ke")+"y",56},{lantern,280}},0),QStringList{"key"}),QStringList{"key: "+lantern});
  // A word with no digit far from a label is no value ("Password    Show").
  QCOMPARE(found(placed({{"Password",24},{"Show",280}},0),QStringList{"key"}),QStringList{});
  // A label and its value below it, in a field.
  auto field=placed({{"Password",28}},0)+placed({{strong,38}},1);
  QCOMPARE(found(field,QStringList{"key"}),QStringList{"key: "+strong});
  // Not a value a column away or far below.
  field.last().rect.translate(400,0);QCOMPARE(found(field,QStringList{"key"}),QStringList{});
  auto far=placed({{"Password",28}},0)+placed({{strong,38}},4);QCOMPARE(found(far,QStringList{"key"}),QStringList{});
  // #2987: recovery codes below a sentence, but not a list that starts much further down.
  const auto codes=[&](int line){return placed({{"Recovery",28},{"codes",100}},0)+placed({{"Each",28},{"code",68},{"works",108},{"once.",156}},1)
    +placed({{"ABCD-1234",28},{"EFGH-5678",120}},line)+placed({{"JKLM-9012",28},{"NPQR-3456",120}},line+1);};
  QCOMPARE(found(codes(2),QStringList{"key"}),(QStringList{"key: ABCD-1234 EFGH-5678","key: JKLM-9012 NPQR-3456"}));
  QCOMPARE(found(codes(8),QStringList{"key"}),QStringList{});
  // Neon on #3000: a path before the heading does not widen its column to a list at the window's left.
  const auto path=placed({{"Settings",20},{"/",92},{"Security",108},{"/",180},{"Recovery",196},{"codes",268}},0);
  QCOMPARE(found(path+placed({{"Billing",20},{"history",84},{"9f3k2-x7m1q",196}},1),QStringList{"key"}),QStringList{"key: 9f3k2-x7m1q"});
  const auto dashes=placed({{"Settings",20},{"-",92},{"Security",108},{"-",180},{"Recovery",196},{"codes",268}},0);
  QCOMPARE(found(dashes+placed({{"Profile",108},{"Keys",164},{"9f3k2-x7m1q",212}},1),QStringList{"key"}),QStringList{"key: 9f3k2-x7m1q"});
  // A translated label above its value (Sol on #1952).
  QCOMPARE(found(placed({{QString::fromUtf8("Hasło:"),28}},0)+placed({{strong,38}},1),QStringList{"key"}),QStringList{"key: "+strong});
  QCOMPARE(found(placed({{QString::fromUtf8("Mật"),28},{QString::fromUtf8("khẩu"),64}},0)+placed({{strong,38}},1),QStringList{"key"}),QStringList{"key: "+strong});
  // A right-to-left label alone on its row, written visually with its colon first.
  QCOMPARE(found(placed({{QString::fromUtf8(":סיסמה"),28}},0)+placed({{strong,38}},1),QStringList{"key"}),QStringList{"key: "+strong});
  // ...with its colon read as a word of its own.
  QCOMPARE(found(placed({{":",28},{QString::fromUtf8("סיסמה"),40}},0)+placed({{strong,38}},1),QStringList{"key"}),QStringList{"key: "+strong});
  // "Forgot password?" under a label is a link, not a value.
  QCOMPARE(found(placed({{"Password",28}},0)+placed({{"Forgot",38},{"password?",94}},1),QStringList{"key"}),QStringList{});
  // A label ending a tiled window's row: the other window's word is not its value.
  QCOMPARE(found(placed({{"git",10},{"log",42},{"token:",74},{"expired",800}},0),QStringList{"key"}),QStringList{});
  // #3788: an adjacent card's translated Wi-Fi label is no value, while passphrases/passwords containing "secret" stay covered.
  QCOMPARE(found(placed({{"WLAN",24},{"Passwort",64},{"WLAN",280},{QString::fromUtf8("Schlüssel"),320}},0),QStringList{"key"}),QStringList{});
  const auto garden=QString("my secret ")+"garden 42";
  QCOMPARE(found(placed({{"WPA",24},{"Pre-Shared",56},{QString("Ke")+"y",144},{"my",280},{"secret",304},{"garden",360},{"42",416}},0),QStringList{"key"}),QStringList{"key: "+garden});
  const auto secVal=QString("secret_")+"9f3a2b7c";
  QCOMPARE(found(placed({{"Password",24},{secVal,280}},0),QStringList{"key"}),QStringList{"key: "+secVal});
 }
 // #1941 (Sol on #1952): a wallet's seed phrase beside a numbered list in another window that starts higher up:
 // the wallet's own label, below the list's start, still takes its column; the list stays visible.
 // #1965: recognition splits a connection string's password at its @ with no space: the password runs on
 // into the next box (Sol on #1967).
 void connectionStringPasswordSplitAtItsAt() {
  const QString first="postgres://app:p@",second=QString("ss!w0")+"rd@db.internal:5432/app";
  QList<RecognizedWord> page;
  page.append({first,QRect(10,10,int(first.size())*8,20),90,0});
  page.append({second,QRect(10+int(first.size())*8+1,10,int(second.size())*8,20),90,0});
  QCOMPARE(found(page,QStringList{"key"}),QStringList{"key: "+first+" "+second});
  // ...digits first, then the rest glued: still a password, not a port (CodeRabbit on #1967).
  const QString digits="postgres://app:1234",rest=QString("q@x")+"y@db/app";
  QList<RecognizedWord> glued;
  glued.append({digits,QRect(10,10,int(digits.size())*8,20),90,0});
  glued.append({rest,QRect(10+int(digits.size())*8+1,10,int(rest.size())*8,20),90,0});
  QCOMPARE(found(glued,QStringList{"key"}),QStringList{"key: "+digits+" "+rest});
  // ...but an @ that starts a word after a space is another word: an address beside a URL is no password.
  const QString url="https://app:example",mail="@alice@example.com";
  QList<RecognizedWord> spaced;
  spaced.append({url,QRect(10,10,int(url.size())*8,20),90,0});
  spaced.append({mail,QRect(10+int(url.size())*8+8,10,int(mail.size())*8,20),90,0});
  QCOMPARE(found(spaced,QStringList{"key"}),QStringList{});
  // ...and a port before a word space keeps the next word's addresses out of it (Sol on #1967).
  const QString host="http://localhost:3000",list="a@b.co,c@d.co";
  QList<RecognizedWord> port;
  port.append({host,QRect(10,10,int(host.size())*8,20),90,0});
  port.append({list,QRect(10+int(host.size())*8+8,10,int(list.size())*8,20),90,0});
  QCOMPARE(found(port,QStringList{"key"}),QStringList{});
 }
 void seedPhraseBesideAnotherList() {
  const QStringList seed{"abandon","ability","able","about","above","absent","absorb","abstract","absurd","abuse","access","accident"};
  const QStringList shopping{"apples","bread","milk","eggs","butter","cheese","rice","beans","onions","garlic","lemons","coffee"};
  QList<RecognizedWord> page;
  const auto put=[&](const QString& text,int x,int line){page.append({text,QRect(x,line*40,int(text.size())*8,20),90,line});};
  for(int i=0;i<12;++i){put(QString::number(i+1)+".",20,i);put(shopping.at(i),44,i);}
  put("Secret",900,2);put("Recovery",956,2);put("Phrase",1028,2);
  for(int i=0;i<12;++i){const int row=3+i/3,col=i%3;put(QString::number(i+1)+".",900+col*200,row);put(seed.at(i),924+col*200,row);}
  QStringList expected;for(int i=0;i<12;++i)expected<<"key: "+QString::number(i+1)+". "+seed.at(i);
  QCOMPARE(found(page,QStringList{"key"}),expected);
  // ...and with the other window on the right, nothing beside the label, and a "0." of its own.
  QList<RecognizedWord> right;
  const auto at=[&](const QString& text,int x,int line){right.append({text,QRect(x,line*40,int(text.size())*8,20),90,line});};
  at("Secret",24,0);at("Recovery",80,0);at("Phrase",152,0);
  for(int i=0;i<12;++i){const int row=1+i/3,col=i%3;at(QString::number(i+1)+".",24+col*200,row);at(seed.at(i),48+col*200,row);}
  at("0.",900,2);at("note",924,2);for(int i=0;i<5;++i){at(QString::number(i+1)+".",900,3+i);at(shopping.at(i),924,3+i);}
  QCOMPARE(found(right,QStringList{"key"}),expected);
  // ...and that window's list going on past 24 (CodeRabbit on #1952).
  at("25.",900,8);at("note",924,8);
  QCOMPARE(found(right,QStringList{"key"}),expected);
  // The m74 and k72 page: the phrase one word a row under its label, a shopping list beside it under its own
  // heading, whose "10." to "12." start left of the single-digit numbers.
  QList<RecognizedWord> page2;
  const auto put2=[&](const QString& text,int x,int line,int width=-1){page2.append({text,QRect(x,line*26,width<0?int(text.size())*9:width,20),90,line});};
  put2("Secret",30,0);put2("Recovery",118,0);put2("Phrase",239,0);put2("Shopping",416,0);put2("list",542,0);
  for(int i=0;i<12;++i){put2(QString::number(i+1)+".",i<9?36:28,1+i);put2(seed.at(i),60,1+i);put2(QString::number(i+1)+".",i<9?424:411,1+i);put2(shopping.at(i),452,1+i);}
  QCOMPARE(found(page2,QStringList{"key"}),expected);
  // ...and a phrase column just left of the next window's heading stays the phrase's: only a two-digit number
  // beside that window's own one-digit numbers is the other list's (Sol on #1952).
  QList<RecognizedWord> page3;
  const auto put3=[&](const QString& text,int x,int line){page3.append({text,QRect(x,line*26,int(text.size())*9,20),90,line});};
  put3("Secret",30,0);put3("Recovery",92,0);put3("Phrase",173,0);put3("Notes",416,0);
  for(int i=0;i<12;++i){const int row=1+i/3,col=i%3;put3(QString::number(i+1)+".",30+col*185,row);put3(seed.at(i),54+col*185,row);}
  QCOMPARE(found(page3,QStringList{"key"}),expected);
 }
 // #1941: a code's content holds a secret Keys and tokens covers: a 2FA enrolment, a Wi-Fi network's
 // password, or a key the rules find. An open network, a link or plain text is none.
 void codesHoldingSecrets() {
  const auto seed=QString("JBSWY3DP")+"EHPK3PXP";
  QCOMPARE(quickRedact::codeSecret("otpauth://totp/Example:alice@example.com?secret="+seed+"&issuer=Example"),QString("otp"));
  QCOMPARE(quickRedact::codeSecret("otpauth-migration://offline?data="+seed),QString("otp"));
  QCOMPARE(quickRedact::codeSecret("WIFI:T:WPA;S:HomeNet;P:"+QString("orchard")+"\\;lantern;;"),QString("wifi"));
  // A later empty P or T:nopass does not clear a password a reader takes (Sol on #1952).
  QCOMPARE(quickRedact::codeSecret("WIFI:T:WPA;P:"+QString("orchard")+"-lantern;S:HomeNet;P:;T:nopass;;"),QString("wifi"));
  // An escaped semicolon in the network's name makes no password field of its own.
  QVERIFY(quickRedact::codeSecret("WIFI:T:WPA;S:Cafe\\;P:decoy;;")!=QString("wifi"));
  // The whole content is read, however many lines it has.
  QCOMPARE(quickRedact::codeSecret("header"+QString(401,'\n')+"PASSWORD="+QString("Crane")+"7Queue"),QString("key"));
  QCOMPARE(quickRedact::codeSecret("WIFI:T:nopass;S:Cafe;P:;;"),QString());
  QCOMPARE(quickRedact::codeSecret("WIFI:S:Cafe;T:nopass;;"),QString());
  QCOMPARE(quickRedact::codeSecret("GITHUB_TOKEN="+QString("gh")+"p_"+"aB3dE5fG7hJ9kL1mN3pQ5rS7tU9vW1xY3zA5"),QString("key"));
  QCOMPARE(quickRedact::codeSecret("https://example.com/menu"),QString());
  QCOMPARE(quickRedact::codeSecret("Table 12, ask for the wine list"),QString());
 }
 // #3777: contact (vCard, MECARD, mailto:, tel:) and SEPA payment (GiroCode / EPC) QR codes match
 // the user's selected categories, while ordinary URLs (including numeric paths/IDs), open Wi-Fi,
 // calendar events and plain text stay uncovered.
 void codesMatchSelectedCategories() {
  const QStringList everything=quickRedact::categories();
  const auto match=[](const QString& content,const QStringList& cats,const quickRedact::Sources& src={}){
   const auto res=quickRedact::matchCodes({content},cats,src);
   return res.codeMatches.isEmpty()?quickRedact::CodeMatch{}:res.codeMatches.first();
  };
  // vCard with phone and email.
  const QString vcard=QStringLiteral("BEGIN:VCARD\nVERSION:3.0\nFN:Maren Lindqvist\nN:Lindqvist;Maren;;;\nTEL;TYPE=CELL:+14155550192\nEMAIL;TYPE=INTERNET:maren.lindqvist@northwind.example\nUID:urn:uuid:12345678-1234-1234-1234-123456789012\nREV:20260415T120000Z\nEND:VCARD");
  QCOMPARE(match(vcard,{"email"}),(quickRedact::CodeMatch{0,"email","email"}));
  QCOMPARE(match(vcard,{"phone"}),(quickRedact::CodeMatch{0,"phone","phone"}));
  QCOMPARE(match(vcard,{"email","phone"}),(quickRedact::CodeMatch{0,"email","email"}));
  QCOMPARE(match(vcard,{"ip","card","key"}),quickRedact::CodeMatch{});
  QCOMPARE(match(vcard,{"name"},quickRedact::Sources{"mlindqvist","Maren Lindqvist",{},{}}),(quickRedact::CodeMatch{0,"name","name"}));
  QCOMPARE(match(vcard,{"list"},quickRedact::Sources{{},{},{"northwind"},{}}),(quickRedact::CodeMatch{0,"list","list"}));
  QCOMPARE(match(vcard,{"list"},quickRedact::Sources{{},{},{},{R"(Maren\s+Lindqvist)"}}),(quickRedact::CodeMatch{0,"list","list"}));
  // vCard with folded lines and URI-typed TEL.
  const QString foldedVcard=QStringLiteral("BEGIN:VCARD\r\nVERSION:4.0\r\nitem1.EMAIL:\r\n maren.lindqvist@northwind.example\r\nTEL;VALUE=URI:tel:+1-415-555-0192;ext=42\r\nEND:VCARD");
  QCOMPARE(match(foldedVcard,{"email"}),(quickRedact::CodeMatch{0,"email","email"}));
  QCOMPARE(match(foldedVcard,{"phone"}),(quickRedact::CodeMatch{0,"phone","phone"}));
  // vCard with only a name and URL (numeric path ID, no TEL/EMAIL) stays uncovered by email/phone/card/ip/key.
  const QString plainVcard=QStringLiteral("BEGIN:VCARD\nVERSION:3.0\nFN:Northwind Cafe\nURL:https://northwind.example/locations/12345678\nEND:VCARD");
  QCOMPARE(match(plainVcard,{"email","phone","ip","card","key"}),quickRedact::CodeMatch{});
  // MECARD.
  const QString mecard=QStringLiteral("MECARD:N:Lindqvist,Maren;TEL:+14155550192;EMAIL:maren.lindqvist@northwind.example;URL:https\\://northwind.example;;");
  QCOMPARE(match(mecard,{"email"}),(quickRedact::CodeMatch{0,"email","email"}));
  QCOMPARE(match(mecard,{"phone"}),(quickRedact::CodeMatch{0,"phone","phone"}));
  QCOMPARE(match(mecard,{"ip","card","key"}),quickRedact::CodeMatch{});
  QCOMPARE(match(mecard,{"name"},quickRedact::Sources{"mlindqvist","Maren Lindqvist",{},{}}),(quickRedact::CodeMatch{0,"name","name"}));
  QCOMPARE(match("MECARD:N:Northwind Cafe;URL:https\\://northwind.example;;",{"email","phone","ip","card","key"}),quickRedact::CodeMatch{});
  // mailto: and tel:.
  QCOMPARE(match("mailto:maren.lindqvist@northwind.example?subject=Hello",{"email"}),(quickRedact::CodeMatch{0,"email","email"}));
  QCOMPARE(match("mailto:maren.lindqvist@northwind.example",{"phone","ip","card","key"}),quickRedact::CodeMatch{});
  QCOMPARE(match("tel:+14155550192",{"phone"}),(quickRedact::CodeMatch{0,"phone","phone"}));
  QCOMPARE(match("tel:+1-415-555-0192;ext=101",{"phone"}),(quickRedact::CodeMatch{0,"phone","phone"}));
  QCOMPARE(match("tel:+14155550192",{"email","ip","card","key"}),quickRedact::CodeMatch{});
  // SEPA payment QR code (GiroCode / EPC).
  const QString giro=QStringLiteral("BCD\n002\n1\nSCT\nCOBADEFFXXX\nLukas Weber\nDE89370400440532013000\nEUR42.50");
  QCOMPARE(match(giro,{"card"}),(quickRedact::CodeMatch{0,"card","payment"}));
  QCOMPARE(match(giro,everything),(quickRedact::CodeMatch{0,"card","payment"}));
  QCOMPARE(match(giro,{"email","phone","ip","key"}),quickRedact::CodeMatch{});
  QCOMPARE(match(giro,{"name"},quickRedact::Sources{"lweber","Lukas Weber",{},{}}),(quickRedact::CodeMatch{0,"name","name"}));
  // SEPA Instant with empty BIC (v002 allows omitted BIC).
  QCOMPARE(match("BCD\n002\n1\nINST\n\nLukas Weber\nDE89370400440532013000",{"card"}),(quickRedact::CodeMatch{0,"card","payment"}));
  // IP host URL and phone/email URLs.
  QCOMPARE(match("http://192.168.10.25:8080/admin",{"ip"}),(quickRedact::CodeMatch{0,"ip","ip"}));
  QCOMPARE(match("http://[2001:db8::1]/status",{"ip"}),(quickRedact::CodeMatch{0,"ip","ip"}));
  QCOMPARE(match("https://wa.me/14155550192",{"phone"}),(quickRedact::CodeMatch{0,"phone","phone"}));
  QCOMPARE(match("https://example.com/invite?email=maren.lindqvist%40northwind.example",{"email"}),(quickRedact::CodeMatch{0,"email","email"}));
  // Existing 2FA and Wi-Fi secrets keep their kinds under key, winning over email on otpauth.
  const auto seed=QString("JBSWY3DP")+"EHPK3PXP";
  QCOMPARE(match("otpauth://totp/Example:maren@northwind.example?secret="+seed,everything),(quickRedact::CodeMatch{0,"key","otp"}));
  QCOMPARE(match("WIFI:T:WPA;S:HomeNet;P:"+QString("orchard")+"-lantern;;",everything),(quickRedact::CodeMatch{0,"key","wifi"}));
  // Ordinary QR codes MUST stay uncovered even with all categories enabled.
  for(const QString& ordinary:{
   QStringLiteral("https://example.com/menu"),
   QStringLiteral("https://put.gd/docs/guide"),
   QStringLiteral("https://github.com/org/repo/actions/runs/1714797062"),
   QStringLiteral("https://example.com/products/12345678?id=4155550192"),
   QStringLiteral("https://example.com/order?id=4111111111111111"),
   QStringLiteral("https://example.com/releases/1.2.3.4/notes"),
   QStringLiteral("https://mastodon.social/@northwind"),
   QStringLiteral("WIFI:T:nopass;S:Cafe12345678;P:;;"),
   QStringLiteral("Table 12, ask for the wine list"),
   QStringLiteral("geo:37.7749,-122.4194"),
   QStringLiteral("BEGIN:VEVENT\nSUMMARY:Team Lunch\nDTSTART:20260415T120000Z\nDTEND:20260415T130000Z\nUID:12345678@calendar.example.com\nLOCATION:Northwind Cafe\nEND:VEVENT"),
  }){
   QCOMPARE(match(ordinary,everything),quickRedact::CodeMatch{});
  }
  // Batch matchCodes shares one PatternMatcher call for remaining unmatched codes.
  int matcherCalls=0;
  const quickRedact::PatternMatcher counter=[&](const QStringList& subjects,const quickRedact::Breaks& breaks,const QStringList& pats){
   ++matcherCalls;
   QList<quickRedact::PatternOutcome> outcomes;
   quickRedact::matchPatterns(subjects,pats,[&](quickRedact::PatternOutcome o){outcomes.append(std::move(o));},breaks);
   return outcomes;
  };
  const auto batch=quickRedact::matchCodes({vcard,"https://example.com/menu","TICKET-9988"},
   {"email","list"},quickRedact::Sources{{},{},{},{R"(TICKET-\d+)"}},2000,nullptr,counter);
  QCOMPARE(matcherCalls,1);
  QCOMPARE(batch.codeMatches.size(),2);
  QCOMPARE(batch.codeMatches.at(0),(quickRedact::CodeMatch{0,"email","email"}));
  QCOMPARE(batch.codeMatches.at(1),(quickRedact::CodeMatch{2,"list","list"}));
 }
 // #1618, decision 3: the account's names and the user's own list. Words
 // are literal, never a regex, compared ignoring case and accents.
 // Sol on #1826 (S17): two 8-digit phone numbers in table columns read as 4-4-4-4; the wide gap between the
 // columns keeps them two numbers, both found. The same groups evenly spaced are one card-shaped number.
 // #1939 (#1931 fuzz group 5): numbers stop at a column gap of more than about two characters, so table
 // and log columns are not one number; a card printed with wide, even gaps is still one card.
 void numbersStopAtColumnGaps() {
  const auto row=[](const QList<QPair<QString,int>>& cells){QList<RecognizedWord> out;int x=0;for(const auto& [text,gap]:cells){out.append({text,QRect(x,0,int(text.size())*8,20),90,0});x+=int(text.size())*8+gap;}return out;};
  // A week of a month view, cells three characters apart: neither a card (Luhn holds) nor a phone.
  QCOMPARE(found(row({{"19",24},{"20",24},{"21",24},{"22",24},{"23",24},{"24",24},{"25",24}}),all),QStringList{});
  // An access log's status and size in columns.
  QCOMPARE(found(row({{"200",40},{"5123",8}}),all),QStringList{});
  // Two spaces in a monospace font stay a join.
  QCOMPARE(found(row({{"4111",16},{"1111",16},{"1111",16},{"1111",8}}),QStringList{"card"}),QStringList{"card: 4111 1111 1111 1111"});
  // Wide, even gaps: one card.
  QCOMPARE(found(row({{"4111",40},{"1111",40},{"1111",40},{"1111",8}}),QStringList{"card"}),QStringList{"card: 4111 1111 1111 1111"});
  // A reference number a column before a card.
  QCOMPARE(found(row({{"12",60},{"4111",8},{"1111",8},{"1111",8},{"1111",8}}),QStringList{"card"}),QStringList{"card: 4111 1111 1111 1111"});
  // A card with one wider gap (a box a little off) is still a card (Sol on #1957).
  QCOMPARE(found(row({{"4111",8},{"1111",24},{"1111",8},{"1111",8}}),QStringList{"card"}),QStringList{"card: 4111 1111 1111 1111"});
  // #3028: so is one with a digit read twice, but not the cells of a table.
  QCOMPARE(found(row({{"6011",40},{"00009",40},{"9013",40},{"9424",8}}),QStringList{"card"}),QStringList{"card: 6011 00009 9013 9424"});
  QCOMPARE(found(row({{"6011",8},{"00009",24},{"9013",8},{"9424",8}}),QStringList{"card"}),QStringList{"card: 6011 00009 9013 9424"});
  QCOMPARE(found(row({{"6011",8},{"00009",120},{"9013",8},{"9424",8}}),QStringList{"card"}),QStringList{});
  QCOMPARE(found(row({{"3000",40},{"3100",40},{"3200",40},{"33000",8}}),QStringList{"card"}),QStringList{});
  // The values of a free row sit in columns under free's header, each an unbroken count; the same row
  // without the header is a pane beside a phone column (Sol on #1957), and its numbers stay phones.
  {auto mem=row({{"Mem:",40},{"16303428",40},{"8123456",40},{"1234567",8}});
   QCOMPARE(found(mem,QStringList{"phone"}).size(),qsizetype(3));
   auto header=row({{"total",80},{"used",40},{"free",8}});
   for(auto& w:mem){w.line=1;w.rect.translate(0,30);}
   header.append(mem);
   QCOMPARE(found(header,all),QStringList{});
   // ...also with the label's colon read as its own word (m74: Mem : 32755180 3379508 ...).
   auto split=row({{"total",80},{"used",40},{"free",8}});
   auto mem2=row({{"Mem",4},{":",40},{"32755180",40},{"3379508",40},{"8842284",40},{"1013460",8}});
   for(auto& w:mem2){w.line=1;w.rect.translate(0,30);}
   split.append(mem2);
   QCOMPARE(found(split,all),QStringList{});}
  // A long numeric row stays fast (Sol on #1957: the card retry once grew with the cube of its length).
  {QList<QPair<QString,int>> zeros;for(int i=0;i<2048;++i)zeros.append({QStringLiteral("0000"),8});
   const auto ms=cpuMs([&]{found(row(zeros),QStringList{"card","phone","ip"});});QVERIFY2(ms<2000,qPrintable(QString::number(ms)));}
  // A clipped cell's box overlapping the card, or touching it, is another field.
  QCOMPARE(found(row({{"6677",8},{"7068",-20},{"5193",8},{"8349",8},{"3122",8},{"9635",8}}),QStringList{"card"}),QStringList{"card: 5193 8349 3122 9635"});
  QCOMPARE(found(row({{"6011",8},{"0293",8},{"7603",8},{"0105",1},{"23",8}}),QStringList{"card"}),QStringList{"card: 6011 0293 7603 0105"});
 }
 void columnsOfPhoneNumbersAreNotOneCard() {
  const auto row=[](int gap){QList<RecognizedWord> out;int x=0;for(const auto* text:{"7946","0958","7946","0959"}){out.append({QString::fromLatin1(text),QRect(x,0,32,20),90,0});x+=32+(out.size()==2?gap:8);}return out;};
  QCOMPARE(found(row(120),QStringList{"phone"}),(QStringList{"phone: 7946 0958","phone: 7946 0959"}));
  QCOMPARE(found(row(8),QStringList{"phone"}),QStringList{});
 }
 // #1859: a token that ends its line takes a token-shaped next line only where a wrap leaves it:
 // right below, about a line height down, starting no further right than the line above.
 void aTokenTakesOnlyALineAWrapLeaves() {
  const auto token=QString("gh")+"p_"+"aB3dE5fG7hJ9kL1mN3pQ"+"5rS7tU9vW";
  const auto page=[&](int dx,int dy){auto out=words("Your token "+token+" | 1xY3zA5bC7");out.last().rect.translate(dx,dy);return out;};
  QCOMPARE(found(page(0,0),QStringList{"key"}),QStringList{"key: "+token+" 1xY3zA5bC7"});
  QCOMPARE(found(page(0,350),QStringList{"key"}),QStringList{"key: "+token});
  QCOMPARE(found(page(600,0),QStringList{"key"}),QStringList{"key: "+token});
  // Sol on #1863: word boxes are shorter than the line pitch (rows 50 px apart, boxes 20 px high)...
  QCOMPARE(found(page(0,20),QStringList{"key"}),QStringList{"key: "+token+" 1xY3zA5bC7"});
  // ...and a wide gap between words above is no character width.
  auto spread=page(0,0);spread[2].rect.translate(400,0);spread.last().rect.translate(60,0);
  QCOMPARE(found(spread,QStringList{"key"}),QStringList{"key: "+token});
 }
 // #1895: a table's label cell a column away from its value is not part of the token.
 void aLabelCellStaysOutOfTheToken() {
  const auto aws=QString("AK")+"IA"+"IOSFODNN7"+"EXAMPLE";
  auto page=words("AWS "+aws);
  QCOMPARE(found(page,QStringList{"key"}),QStringList{"key: AWS "+aws});
  page.last().rect.translate(32,0);
  QCOMPARE(found(page,QStringList{"key"}),QStringList{"key: "+aws});
  // A key split after its own prefix by the same gap stays one token.
  {const auto split=words(QString("id AK")+"IA IOSFODNN7"+"EXAMPLE");auto moved=split;moved.last().rect.translate(32,0);
   QCOMPARE(found(moved,QStringList{"key"}),QStringList{QString("key: AK")+"IA IOSFODNN7"+"EXAMPLE"});}
  {const auto split=words(QString("ID:AK")+"IA IOSFODNN7"+"EXAMPLE");auto moved=split;moved.last().rect.translate(32,0);
   QCOMPARE(found(moved,QStringList{"key"}),QStringList{QString("key: ID:AK")+"IA IOSFODNN7"+"EXAMPLE"});}
  page.last().rect.translate(118,0);
  QCOMPARE(found(page,QStringList{"key"}),QStringList{"key: "+aws});
 }
 // #1894: in an editor's .env file the lines after a token are new assignments, numbered or not, never
 // the token's wrapped remainder; a remainder with no "=" inside still is.
 void aNewAssignmentIsNoWrappedRemainder() {
  const auto secret=QString("wJalrXUtnFEMI/K7MDENG/")+"bPxRfiCYzK9q2Lm4ab";
  const auto session=QString("SESSION_SECRET=")+"q9Lm2Vx7Tz4Rb8Nc1Kp6";
  QCOMPARE(found(words("3 AWS_SECRET_ACCESS_KEY="+secret+" | 4 "+session+" | 5 PORT=8080"),QStringList{"key"}).first(),"key: 3 AWS_SECRET_ACCESS_KEY="+secret);
  QCOMPARE(found(words("AWS_SECRET_ACCESS_KEY="+secret+" | "+session),QStringList{"key"}).first(),"key: AWS_SECRET_ACCESS_KEY="+secret);
  // A line number recognition misread as a sign ("&" for 8) still starts a new line.
  QCOMPARE(found(words("7 AWS_SECRET_ACCESS_KEY="+secret+" | & "+session),QStringList{"key"}).first(),"key: 7 AWS_SECRET_ACCESS_KEY="+secret);
  QCOMPARE(found(words("AWS_SECRET_ACCESS_KEY="+secret+" | Xc4Vb9Nm1QwEr3Ty8Ui5=="),QStringList{"key"}),QStringList{"key: AWS_SECRET_ACCESS_KEY="+secret+" Xc4Vb9Nm1QwEr3Ty8Ui5=="});
  // Sol on #1901: padding before closing punctuation is a remainder's end; an empty assignment and a
  // digest line are not remainders.
  QCOMPARE(found(words("KEY=\""+secret+" | Xc4Vb9Nm1QwEr3Ty8Ui5=\","),QStringList{"key"}),QStringList{"key: KEY=\""+secret+" Xc4Vb9Nm1QwEr3Ty8Ui5=\","});
  QCOMPARE(found(words("AWS_SECRET_ACCESS_KEY="+secret+" | DATABASE_URL="),QStringList{"key"}),QStringList{"key: AWS_SECRET_ACCESS_KEY="+secret});
  QCOMPARE(found(words("AWS_SECRET_ACCESS_KEY="+secret+" | DATABASE_URL=\"\""),QStringList{"key"}),QStringList{"key: AWS_SECRET_ACCESS_KEY="+secret});
  QCOMPARE(found(words("KEY=\""+secret+" | Xc4Vb9Nm1QwEr3Ty8Ui5==\u201D // note"),QStringList{"key"}),QStringList{"key: KEY=\""+secret+" Xc4Vb9Nm1QwEr3Ty8Ui5==\u201D"});
  QCOMPARE(found(words("AWS_SECRET_ACCESS_KEY="+secret+" | DEBUG_MODE = 0"),QStringList{"key"}),QStringList{"key: AWS_SECRET_ACCESS_KEY="+secret});
  // #1914: an inline comment after padding read as its own word, and an empty detached assignment.
  QCOMPARE(found(words("KEY="+secret+" | Xc4Vb9Nm1QwEr3Ty8Ui5 = # development"),QStringList{"key"}),QStringList{"key: KEY="+secret+" Xc4Vb9Nm1QwEr3Ty8Ui5 ="});
  QCOMPARE(found(words("AWS_SECRET_ACCESS_KEY="+secret+" | DATABASE_URL = # dev"),QStringList{"key"}),QStringList{"key: AWS_SECRET_ACCESS_KEY="+secret});
  QCOMPARE(found(words("KEY=\""+secret+" | Xc4Vb9Nm //Q1WEr3Ty8Ui5==\""),QStringList{"key"}),QStringList{"key: KEY=\""+secret+" Xc4Vb9Nm //Q1WEr3Ty8Ui5==\""});
  QCOMPARE(found(words("AWS_SECRET_ACCESS_KEY="+secret+" | DATABASE_URL ="),QStringList{"key"}),QStringList{"key: AWS_SECRET_ACCESS_KEY="+secret});
  QCOMPARE(found(words("KEY="+secret+" | shaB7m2QaK8V= # dev"),QStringList{"key"}),QStringList{"key: KEY="+secret+" shaB7m2QaK8V="});
  QCOMPARE(found(words("KEY="+secret+" | Xc4Vb9Nm1QwEr3Ty8Ui5 ="),QStringList{"key"}),QStringList{"key: KEY="+secret+" Xc4Vb9Nm1QwEr3Ty8Ui5 ="});
  QCOMPARE(found(words("KEY="+secret+" | shaB7m2QaK8V="),QStringList{"key"}),QStringList{"key: KEY="+secret+" shaB7m2QaK8V="});
  QCOMPARE(found(words("KEY=\""+secret+" | shaB7m2QaK8V\""),QStringList{"key"}),QStringList{"key: KEY=\""+secret+" shaB7m2QaK8V\""});
  QCOMPARE(found(words("AWS_SECRET_ACCESS_KEY="+secret+" | SHA1 "+QString("efd984b6b1813c2c344524c7")+"8d8f21a76afb9fab"),QStringList{"key"}),QStringList{"key: AWS_SECRET_ACCESS_KEY="+secret});
 }
 void namesAndListsMatchTheirSpellings_data() {
  QTest::addColumn<QString>("page");QTest::addColumn<QStringList>("categories");QTest::addColumn<quickRedact::Sources>("sources");QTest::addColumn<QStringList>("expected");
  const QStringList name{"name"},list{"list"};
  const auto me=account("phudson","Patrick Hudson");const auto entry=terms({"Patrick Hudson"});
  // The Patrick Hudson table: as a list entry and as the account's name.
  for(const auto& [row,page,marked]:QList<std::tuple<const char*,QString,QString>>{
   {"spaced","My name is Patrick Hudson","Patrick Hudson"},{"dashed","my github username is patrick-hudson","patrick-hudson"},
   {"underscored","user patrick_hudson here","patrick_hudson"},{"run together","PatrickHudson","PatrickHudson"},
   {"before an @","mail patrick.hudson@x.io today","patrick.hudson@x.io"},{"i read as l","Signed in as Patrlck Hudson","Patrlck Hudson"},
   {"split by recognition","by patrick- hudson","patrick- hudson"},{"a spaced dash","Patrick - Hudson wrote","Patrick - Hudson"},
   {"curly apostrophe","Patrick Hudson’s notes","Patrick Hudson’s"}}){
   QTest::addRow("list entry: %s",row)<<page<<list<<entry<<QStringList{"list: "+marked};
   QTest::addRow("name: %s",row)<<page<<name<<me<<QStringList{"name: "+marked};
  }
  QTest::newRow("name: last, first")<<"Author: Hudson, Patrick"<<name<<me<<QStringList{"name: Hudson, Patrick"};
  QTest::newRow("name: initial and last name")<<"phudson p.hudson P. Hudson p-hudson"<<name<<me<<QStringList{"name: phudson","name: p.hudson","name: P. Hudson","name: p-hudson"};
  QTest::newRow("name: up to four digits after a login")<<"phudson2 phudson1234 phudson12345"<<name<<me<<QStringList{"name: phudson2","name: phudson1234"};
  QTest::newRow("name: each part alone")<<"Patrick wrote to Hudson"<<name<<me<<QStringList{"name: Patrick","name: Hudson"};
  // #1942: a prompt whose "@" recognition read as letters runs the login into the host.
  QTest::newRow("name: a prompt with its @ misread")<<"phudsonPd69:~$ ls | |lphudsonfidevbox:~/src$ | phudson.notes:~ | phudsonia"<<name<<me<<QStringList{"name: phudsonPd69:~$","name: |lphudsonfidevbox:~/src$","name: phudson.notes:~"};
  // Sol on #1956: an "@" that recognition kept names another login.
  QTest::newRow("name: another login's prompt")<<"mphudson@host:/tmp | phudsondev@host:/tmp"<<name<<me<<QStringList{};
  QTest::newRow("name: an @ in the prompt's path")<<"phudsonPd69:~/work@v2"<<name<<me<<QStringList{"name: phudsonPd69:~/work@v2"};
  QTest::newRow("name: a part inside a path and a prompt")<<"cd /home/patrick/project | patrick@d69:~$ ls"<<name<<me<<QStringList{"name: /home/patrick/project","name: patrick@d69:~$"};
  QTest::newRow("name: a wrapped line with the dash at its end")<<"see patrick- | hudson now"<<name<<me<<QStringList{"name: patrick- hudson"};
  QTest::newRow("name: a wrapped line at the column")<<"ABCDEFGHIJKLMNO | PQRSTUVWXYZABCD | Contact Patrick | Hudson today"<<name<<me<<QStringList{"name: Patrick Hudson"};
  QTest::newRow("name: lines without wrap evidence are separate")<<"Patrick | Hudson"<<list<<entry<<QStringList{};
  // Near misses (the over-redaction guard): only the surname in Hudson Bay.
  QTest::newRow("name: near misses")<<"Patricks studied the pattern of pat near Hudson Bay and hudsonia"<<name<<me<<QStringList{"name: Hudson"};
  QTest::newRow("list entry: near misses")<<"patricks pattern pat hudsonia patrick-hudsonx"<<list<<entry<<QStringList{};
  QTest::newRow("list entry: matched only whole")<<"Patrick alone, and Hudson, Patrick"<<list<<entry<<QStringList{};
  QTest::newRow("name: a login")<<"cd /home/user/project | user@host:~$ | user, users username1 user1234 user12345"<<name<<account("user",{})
   <<QStringList{"name: /home/user/project","name: user@host:~$","name: user,","name: user1234"};
  // #3283: a home folder names the login, so one character of it may be read wrong there and nowhere else.
  QTest::newRow("name: a misread login in a home folder")<<"cat /home/lvates/.config/app.conf /Users/lyatcs: /home/lyats/x"<<name<<account("lyates",{})<<QStringList{"name: /home/lvates/.config/app.conf","name: /Users/lyatcs:","name: /home/lyats/x"};
  QTest::newRow("name: rn read as m in a home folder, or one of them wrong")<<"ls /home/htem/notes | ls /home/htetn/x | ls /home/hterin/x | ls /home/em/x"<<name<<account("htern",{})
   <<QStringList{"name: /home/htem/notes","name: /home/htetn/x","name: /home/hterin/x"};
  QTest::newRow("name: a short login with rn in a home folder")<<"ls /home/kem/x | ls /home/key/x | ls /home/em/x"<<name<<account("kern",{})<<QStringList{"name: /home/kem/x"};
  QTest::newRow("name: a home folder's slash read as a letter, or the login in two")<<"ls /homeMlyates/x | ls /home/ly ates/x"<<name<<account("lyates",{})<<QStringList{"name: /homeMlyates/x","name: /home/ly ates/x"};
  QTest::newRow("name: a login in two that ends the line, or loses one letter")<<"See /home/ly ates. | ls /home/lyate s/x"<<name<<account("lyates",{})<<QStringList{"name: /home/ly ates.","name: /home/lyate s/x"};
  QTest::newRow("name: the first piece of a home folder is covered already")<<"ls /home/alex ander/x | scp alexander@host:/home/alexan der/x"<<name<<account("alexander","Alex Smith")
   <<QStringList{"name: /home/alex","name: ander/x","name: alexander@host:/home/alexan","name: der/x"};
  QTest::newRow("name: the second piece of a home folder is covered already")<<"ls /home/alexa nder/smith | PATH=/home/alexamder:/home/ale xander/x"<<name<<account("alexander","Alex Smith")
   <<QStringList{"name: /home/alexa","name: nder/smith","name: PATH=/home/alexamder:/home/ale","name: xander/x"};
  QTest::newRow("name: near the login, but no home folder of it")<<"lvates wrote | /home/shared/lvates | /home/yeats/x | /srv/lvates | /homeMlvates | /home/ly atcs/x"<<name<<account("lyates",{})<<QStringList{};
  QTest::newRow("name: a login and a real name the same")<<"patrick wrote"<<name<<account("patrick","patrick")<<QStringList{"name: patrick"};
  QTest::newRow("name: a part of two letters is skipped")<<"Al went home with Smith and Al Smith"<<name<<account("asmith","Al Smith")<<QStringList{"name: Smith","name: Al Smith"};
  QTest::newRow("name: no account")<<"Patrick Hudson"<<name<<account({},{})<<QStringList{};
  QTest::newRow("accents either way")<<"Jose and José"<<list<<terms({"José"})<<QStringList{"list: Jose","list: José"};
  QTest::newRow("accents in the text")<<"José wrote"<<list<<terms({"Jose"})<<QStringList{"list: José"};
  QTest::newRow("regex characters are literal")<<"x+y? xxy [ACME]* ACME srvdata srv_data srvXdata"<<list<<terms({"x+y?","[ACME]*","srv.data"})
   <<QStringList{"list: x+y?","list: [ACME]*","list: srvdata","list: srv_data"};
  QTest::newRow("a term and a pattern in a code comment")<<"# settings for the acme-build-7 pipeline (JIRA-2210)"<<list<<[]{auto s=terms({"acme-build-7"});s.patterns={"\\bJIRA-\\d+\\b"};return s;}()<<QStringList{"list: acme-build-7","list: (JIRA-2210)"};
  QTest::newRow("a short term is matched exactly")<<"B0b and Bob"<<list<<terms({"Bob"})<<QStringList{"list: Bob"};
  QTest::newRow("a long term reads rn for m")<<"Harnmond and Hammond"<<list<<terms({"Hammond"})<<QStringList{"list: Harnmond","list: Hammond"};
  QTest::newRow("an empty list")<<"Patrick Hudson and anything"<<list<<quickRedact::Sources{}<<QStringList{};
  QTest::newRow("an email wins over a name")<<"mail patrick.hudson@x.io or Patrick"<<QStringList{"email","name","list"}<<quickRedact::Sources{"phudson","Patrick Hudson",{"Patrick Hudson"},{}}
   <<QStringList{"email: patrick.hudson@x.io","name: Patrick"};
  QTest::newRow("a word belongs to one match")<<"Patrick Hudson"<<QStringList{"name","list"}<<quickRedact::Sources{"phudson","Patrick Hudson",{"Hudson"},{}}<<QStringList{"name: Patrick Hudson"};
  QTest::newRow("only the categories asked for")<<"Patrick Hudson"<<QStringList{"email"}<<me<<QStringList{};
  // Decision 6: patterns, case as written, on the joined line text.
  QTest::newRow("pattern: a ticket across a space")<<"see JIRA- 1234 now"<<list<<patterns({R"(\bJIRA-\s*\d+\b)"})<<QStringList{"list: JIRA- 1234"};
  QTest::newRow("pattern: case as written")<<"ACME-12 acme-7"<<list<<patterns({R"(\bacme-\d+)"})<<QStringList{"list: acme-7"};
  QTest::newRow("pattern: (?i)")<<"ACME-12 acme-7"<<list<<patterns({R"((?i)\bacme-\d+)"})<<QStringList{"list: ACME-12","list: acme-7"};
  QTest::newRow("pattern: a hit spanning two words")<<"run build 42 ok"<<list<<patterns({R"(build \d+)"})<<QStringList{"list: build 42"};
  QTest::newRow("pattern: a hit inside a word marks the word")<<"host db7.corp.example up"<<list<<patterns({R"((?i)\b[a-z0-9-]+\.corp\.example\b)"})<<QStringList{"list: db7.corp.example"};
  QTest::newRow("pattern: zero-length hits are skipped")<<"abc 12 JIRA"<<list<<patterns({R"(\d*)",R"((?=JIRA))"})<<QStringList{"list: 12"};
  QTest::newRow("pattern: \\s reaches the next line")<<"ticket ABC- | 99 | ticket ABC | 98"<<list<<patterns({R"(ABC-\n\d+)",R"(ABC\s+98)"})<<QStringList{"list: ABC- 99","list: ABC 98"};
  // #3230: one character of what a pattern names read wrong: l or I for 1 and O for 0 beside a digit, or a dot lost.
  QTest::newRow("pattern: a digit read as a letter")<<"to nodel17.corp.invalid nodeI7.corp.invalid node1O.corp.invalid"<<list<<patterns({R"(\bnode[0-9]+\.corp\.invalid\b)"})<<QStringList{"list: nodel17.corp.invalid","list: nodeI7.corp.invalid","list: node1O.corp.invalid"};
  QTest::newRow("pattern: no digit beside it, or another word")<<"nodel.corp.invalid model17.corp.invalid node3@21.corp.invalid"<<list<<patterns({R"(\bnode[0-9]+\.corp\.invalid\b)",R"(\b[a-z]+[0-9]+\.corp\.invalid\b)"})<<QStringList{"list: model17.corp.invalid"};
  QTest::newRow("pattern: a dot read as a space")<<"on lab-3.office invalid and web12.intra test and web34 intra.test now"<<list<<patterns({R"(\blab-[0-9]+\.office\.invalid\b)",R"(\bweb[0-9]+\.intra\.test\b)"})<<QStringList{"list: lab-3.office invalid","list: web12.intra test","list: web34 intra.test"};
  QTest::newRow("pattern: a space that is no lost dot")<<"wait for example here | example example"<<list<<patterns({R"(\b[a-z]+\.example\b)"})<<QStringList{};
  QTest::newRow("pattern: a word before a short host is no part of it")<<"welcome to corp.example"<<list<<patterns({R"(\b[a-z0-9-]+\.corp\.example\b)"})<<QStringList{};
  QTest::newRow("pattern: only the host's own dots are put back")<<"the office lab-3.office invalid | server db1.corp invalid | host lab-4.office invalid"<<list
   <<patterns({R"(\b(?:[a-z0-9-]+\.)+office\.invalid\b)",R"(\b(?:[a-z0-9-]+\.)+corp\.invalid\b)",R"(\bserver\s+\d+\b)",R"(\bhost\s+lab-[0-9]+\.office\.invalid\b)"})
   <<QStringList{"list: lab-3.office invalid","list: db1.corp invalid","list: host","list: lab-4.office invalid"};
  QTest::newRow("pattern: two patterns' hosts side by side")<<"db1.corp.test web2.office invalid | prod server.office invalid | see office.invalid lab-4.office invalid"<<list
   <<patterns({R"(\b(?:[a-z0-9-]+\.)+office\.invalid\b)",R"(\b(?:[a-z0-9-]+\.)+corp\.(?:invalid|test)\b)",R"(\bprod\s+server\b)"})
   <<QStringList{"list: db1.corp.test","list: web2.office invalid","list: prod","list: server.office invalid","list: lab-4.office invalid"};
  QTest::newRow("pattern: a label that is longer in lower case")<<QString::fromUtf8("web12 stra\xC3\x9F" "e.test")<<list<<patterns({QString::fromUtf8("\\bweb[0-9]+\\.stra\xC3\x9F" "e\\.test\\b")})<<QStringList{QString::fromUtf8("list: web12 stra\xC3\x9F" "e.test")};
  QTest::newRow("pattern: a dot after an optional label")<<"see web12 office.invalid"<<list<<patterns({R"(\b(?:[a-z0-9-]+\.)?office\.invalid\b)"})<<QStringList{"list: web12","list: office.invalid"};
  QTest::newRow("pattern: two dots lost")<<"see web34 intra test"<<list<<patterns({R"(\bweb[0-9]+\.intra\.test\b)"})<<QStringList{"list: web34 intra test"};
  QTest::newRow("pattern: its words where it has no dot between them")<<"for example corp.example | invalid office.invalid | test corp.invalid | dev test"<<list
   <<patterns({R"(\b[a-z0-9-]+\.corp\.example\b)",R"(\b(?:[a-z0-9-]+\.)+office\.invalid\b)",R"(\b(?:[a-z0-9-]+\.)+corp\.(?:invalid|test)\b)",R"(\b[a-z0-9-]+\.(?:dev|prod|test)\b)"})<<QStringList{};
  QTest::newRow("pattern: a real space of its own stays one")<<"server prod.corp invalid | host office invalid"<<list<<patterns({R"(\bserver\s+prod\.corp\.invalid\b)",R"(\bhost\s+office\.invalid\b)"})<<QStringList{"list: server prod.corp invalid","list: host office invalid"};
  QTest::newRow("pattern: a dot before or after a choice")<<"db1.corp test and db2.lab invalid and db3.corp tests"<<list<<patterns({R"(\bdb[0-9]\.(?:corp|lab)[.](?:invalid|test)\b)"})<<QStringList{"list: db1.corp test","list: db2.lab invalid"};
  QTest::newRow("pattern: part of a longer word is no label")<<"office invalidation and mycorp example"<<list<<patterns({R"(office\.invalid)",R"(corp\.example)"})<<QStringList{};
  QTest::newRow("pattern: Unicode properties")<<"Öffnung ÄRGER x"<<list<<patterns({R"(\b\p{Lu}{5}\b)"})<<QStringList{"list: ÄRGER"};
  // Round 1 (#1631), one row per finding.
  QTest::newRow("a pattern's own start-of-pattern items run as typed")<<"JIRA-1"<<list<<patterns({"(*LIMIT_MATCH=99999999)JIRA-\\d"})<<QStringList{"list: JIRA-1"};
  QTest::newRow("M3: an empty alternative still finds the match at that position")<<"see JIRA-7"<<list<<patterns({R"(|JIRA-\d)"})<<QStringList{"list: JIRA-7"};
  QTest::newRow("M3: patterns step over characters outside the BMP")<<QString::fromUtf8("\xF0\x9F\x98\x80 JIRA-5")<<list<<patterns({R"(\p{So}|JIRA-\d)"})
   <<QStringList{QString::fromUtf8("list: \xF0\x9F\x98\x80"),"list: JIRA-5"};
  QTest::newRow("M4: punctuation at an entry's edge stays")<<"env .env /app/.env envy"<<list<<terms({".env"})<<QStringList{"list: .env","list: /app/.env"};
  QTest::newRow("M4: trailing punctuation too")<<"env env. env.x"<<list<<terms({"env."})<<QStringList{"list: env.","list: env.x"};
  QTest::newRow("M4: an entry of punctuation alone matches nothing")<<". .. a.b"<<list<<terms({"."})<<QStringList{};
  QTest::newRow("M5: the login follows the part rules")<<"jane-doe janedoe2 jane_doe jane.doex"<<name<<account("jane.doe",{})<<QStringList{"name: jane-doe","name: janedoe2","name: jane_doe"};
  QTest::newRow("M5: a lone one-letter name builds no form")<<"J went to j and J."<<name<<account("zz","J")<<QStringList{};
  QTest::newRow("M5: last, first leaves out a middle name")<<"Doe, Jane wrote"<<name<<account("zz","Jane Q Doe")<<QStringList{"name: Doe, Jane"};
  QTest::newRow("M6: a doubled separator does not join")<<"Patrick -- Hudson and Patrick - - Hudson"<<list<<entry<<QStringList{};
  QTest::newRow("M6: one separator between spaces joins")<<"Patrick - Hudson and Patrick _ Hudson"<<list<<entry<<QStringList{"list: Patrick - Hudson","list: Patrick _ Hudson"};
  QTest::newRow("M7: overlapping occurrences")<<"ha ha ha"<<list<<terms({"ha ha"})<<QStringList{"list: ha ha","list: ha"};
  QTest::newRow("M8: full case folding")<<QString::fromUtf8("STRASSE Strasse Stra\xC3\x9F" "e")<<list<<terms({QString::fromUtf8("Stra\xC3\x9F" "e")})
   <<QStringList{"list: STRASSE","list: Strasse",QString::fromUtf8("list: Stra\xC3\x9F" "e")};
  QTest::newRow("M8: an Indic vowel sign is a letter, not an accent")<<QString::fromUtf8("\xE0\xA4\x95 \xE0\xA4\x95\xE0\xA4\xBF")<<list<<terms({QString::fromUtf8("\xE0\xA4\x95\xE0\xA4\xBF")})
   <<QStringList{QString::fromUtf8("list: \xE0\xA4\x95\xE0\xA4\xBF")};
  QTest::newRow("M8: a term does not end inside a letter's vowel sign")<<QString::fromUtf8("\xE0\xA4\x95\xE0\xA4\xBF \xE0\xA4\x95")<<list<<terms({QString::fromUtf8("\xE0\xA4\x95")})
   <<QStringList{QString::fromUtf8("list: \xE0\xA4\x95")};
  QTest::newRow("M8: a letter outside the BMP is a word character")<<QString::fromUtf8("\xF0\xA0\x80\x80" "abc abc")<<list<<terms({"abc"})<<QStringList{"list: abc"};
  // Round 2 (#1631), one row per finding.
  QTest::newRow("M12: \\G anchors at the start of a search, as typed")<<"x ID-5 | ID-6 y"<<list<<patterns({R"(\GID-\d+)"})<<QStringList{"list: ID-6"};
  QTest::newRow("M12: (*SKIP) skips what it passed")<<"ID-1 D-2"<<list<<patterns({R"(ID(*SKIP)(*FAIL)|D-\d)"})<<QStringList{"list: D-2"};
  QTest::newRow("M4: a space inside an entry is a join")<<"see # 42 and #42 and #-42 and 42"<<list<<terms({"# 42"})<<QStringList{"list: # 42","list: #42","list: #-42"};
  QTest::newRow("M8: default case folding keeps dotless i apart")<<QString::fromUtf8("kir k\xC4\xB1r KIR")<<list<<terms({QString::fromUtf8("k\xC4\xB1r")})<<QStringList{QString::fromUtf8("list: k\xC4\xB1r")};
  QTest::newRow("M8: capital sharp s folds to ss")<<QString::fromUtf8("STRASSE STRA\xE1\xBA\x9E" "E")<<list<<terms({QString::fromUtf8("stra\xC3\x9F" "e")})<<QStringList{"list: STRASSE",QString::fromUtf8("list: STRA\xE1\xBA\x9E" "E")};
  QTest::newRow("M11: up to two join characters")<<"patrick__hudson patrick--hudson patrick._hudson patrick - hudson patrick___hudson"<<list<<entry
   <<QStringList{"list: patrick__hudson","list: patrick--hudson","list: patrick._hudson","list: patrick - hudson"};
  // Round 3 (#1631).
  QTest::newRow("M4: U+0085 inside an entry is a join too")<<QString::fromUtf8("see # 42 and #42")<<list<<terms({QString::fromUtf8("#\xC2\x85" "42")})<<QStringList{"list: # 42","list: #42"};
  // Round 4 (S4): a lower-to-upper change outside the BMP splits an entry too.
  QTest::newRow("S4: Deseret camel case")<<QString::fromUtf8("\xF0\x90\x90\xA8-\xF0\x90\x90\x81 and \xF0\x90\x90\xA8\xF0\x90\x90\x81")<<list<<terms({QString::fromUtf8("\xF0\x90\x90\xA8\xF0\x90\x90\x81")})
   <<QStringList{QString::fromUtf8("list: \xF0\x90\x90\xA8-\xF0\x90\x90\x81"),QString::fromUtf8("list: \xF0\x90\x90\xA8\xF0\x90\x90\x81")};
  QTest::newRow("terms and patterns together")<<"Hammond filed JIRA-9"<<list<<quickRedact::Sources{{},{},{"Hammond"},{R"(JIRA-\d)"}}<<QStringList{"list: Hammond","list: JIRA-9"};
 }
 void namesAndListsMatchTheirSpellings() {
  QFETCH(QString,page);QFETCH(QStringList,categories);QFETCH(quickRedact::Sources,sources);QFETCH(QStringList,expected);
  const auto candidates=words(page);
  const auto result=quickRedact::find(candidates,categories,sources);
  QCOMPARE(found(candidates,result),expected);QCOMPARE(result.skippedPatterns,QList<int>{});
 }
 // #2941: recognition splits a dotted name beside a dot. "~" in a page is such a gap, 2 px in a line 20 px high, as
 // measured; a space is 8 px.
 void aNameSplitAtADotIsFoundWhole_data() {
  QTest::addColumn<QString>("page");QTest::addColumn<QStringList>("categories");QTest::addColumn<quickRedact::Sources>("sources");QTest::addColumn<QStringList>("expected");
  const QStringList list{"list"},name{"name"};
  const auto host=patterns({R"(\bnode\d+\.corp\.invalid\b)"}),dotted=patterns({R"((?i)\b[a-z0-9-]+(?:\.[a-z0-9-]+)+\b)"});
  QTest::newRow("after a dot")<<"Copy from node17.corp.~invalid tonight"<<list<<host<<QStringList{"list: node17.corp. invalid"};
  QTest::newRow("before a dot")<<"Copy from node17~.corp.invalid tonight"<<list<<host<<QStringList{"list: node17 .corp.invalid"};
  QTest::newRow("at both dots")<<"Copy from node17.~corp~.invalid tonight"<<list<<host<<QStringList{"list: node17. corp .invalid"};
  QTest::newRow("two names on a line")<<"node17.corp.~invalid and node18~.corp.invalid"<<list<<host<<QStringList{"list: node17.corp. invalid","list: node18 .corp.invalid"};
  QTest::newRow("inside an address")<<"ssh admin@node17.corp.~invalid:22"<<list<<host<<QStringList{"list: admin@node17.corp. invalid:22"};
  QTest::newRow("a digit follows")<<"see build7.~2fa.example here"<<list<<patterns({R"(build7\.2fa\.example)"})<<QStringList{"list: build7. 2fa.example"};
  QTest::newRow("the part before the gap matches too")<<"to node17.corp.~invalid now"<<list<<patterns({R"(node17\S*)"})<<QStringList{"list: node17.corp. invalid"};
  QTest::newRow("a pattern written for the gap")<<"to node17.corp.~invalid now"<<list<<patterns({R"(corp\. invalid)"})<<QStringList{"list: node17.corp. invalid"};
  QTest::newRow("a real space stays")<<"Copy from node17.corp. invalid tonight"<<list<<host<<QStringList{};
  QTest::newRow("a sentence ends")<<"All Done.~Next page"<<list<<dotted<<QStringList{};
  QTest::newRow("a sentence ends in a name")<<"open node17.corp.~Then wait"<<list<<dotted<<QStringList{"list: node17.corp."};
  QTest::newRow("a sentence ends before a small letter")<<"ok.~thanks, it runs.~then we wait"<<list<<dotted<<QStringList{};
  QTest::newRow("a sentence ends before a short name")<<"install it.~put.gd starts"<<list<<dotted<<QStringList{"list: put.gd"};
  QTest::newRow("a sentence ends in a name before one letter")<<"we use put.gd.~a new tool"<<list<<dotted<<QStringList{"list: put.gd."};
  QTest::newRow("a longer name after the gap")<<"Copy from build.~lab.example.org tonight"<<list<<dotted<<QStringList{"list: build. lab.example.org"};
  QTest::newRow("an abbreviation")<<"use e.g.~printers or a~.deb file"<<list<<dotted<<QStringList{"list: e.g."};
  QTest::newRow("any dotted name, dotted before the gap")<<"Copy from node17.corp.~invalid tonight"<<list<<dotted<<QStringList{"list: node17.corp. invalid"};
  QTest::newRow("any dotted name, dotted after the gap")<<"Copy from files~.wayne.example tonight"<<list<<dotted<<QStringList{"list: files .wayne.example"};
  QTest::newRow("two labels the pattern holds")<<"ping printer.~lan and nas~.local now"<<list<<patterns({R"(\bprinter\.[a-z]+)",R"([a-z]+\.local\b)"})<<QStringList{"list: printer. lan","list: nas .local"};
  QTest::newRow("a row of dots")<<"wait ..~now"<<list<<dotted<<QStringList{};
  QTest::newRow("another line")<<"see node17.corp. | invalid"<<list<<host<<QStringList{};
  QTest::newRow("a name beside a gap is one match")<<"node18.corp.invalid node19.~corp.example"<<list<<patterns({R"(node\d+\.corp\.\w+)"})<<QStringList{"list: node18.corp.invalid","list: node19. corp.example"};
  QTest::newRow("a list word after a dot")<<"Copy from node17.corp.~invalid tonight"<<list<<terms({"node17.corp.invalid"})<<QStringList{"list: node17.corp. invalid"};
  QTest::newRow("a list word before a dot")<<"Copy from node17~.corp.invalid tonight"<<list<<terms({"node17.corp.invalid"})<<QStringList{"list: node17 .corp.invalid"};
  QTest::newRow("a login after a dot")<<"owner jane.~doe here"<<name<<account("jane.doe",{})<<QStringList{"name: jane. doe"};
  QTest::newRow("a login before a dot")<<"owner jane~.doe here"<<name<<account("jane.doe",{})<<QStringList{"name: jane .doe"};
  // Neon on #2961: syntax and unrelated words of a pattern are no words of the name; a name split at two dots; numbers.
  QTest::newRow("letters of a class")<<"done.~we check run it.~then wait"<<list<<patterns({R"([[:lower:][:digit:]]+\.[[:lower:][:digit:]]+)"})<<QStringList{};
  QTest::newRow("a group's name")<<"what to do.~nothing logged in.~waiting"<<list<<patterns({R"((?<domain>\b[a-z0-9-]+(?:\.[a-z0-9-]+)+\b))"})<<QStringList{};
  QTest::newRow("words the pattern must not match")<<"i am.~fine at example.~now"<<list<<patterns({R"((?i)(?!example\.com)\b[a-z0-9-]+\.[a-z0-9-]+\b)"})<<QStringList{};
  QTest::newRow("part of a word of another branch")<<"logged in.~thanks ready to.~go"<<list<<patterns({R"((?i)\b(?:internal-tool|[a-z0-9-]+\.[a-z0-9-]+)\b)"})<<QStringList{};
  QTest::newRow("any dotted name, split at both dots")<<"Copy from node17.~corp~.invalid tonight"<<list<<dotted<<QStringList{"list: node17. corp .invalid"};
  QTest::newRow("any dotted name, split before and after a label")<<"Copy from node17~.corp.~invalid tonight"<<list<<dotted<<QStringList{"list: node17 .corp. invalid"};
  QTest::newRow("a wildcard between two gaps")<<"Copy from node17.~corp~.invalid tonight"<<list<<patterns({R"(\bnode\d+\.[a-z]+\.invalid\b)"})<<QStringList{"list: node17. corp .invalid"};
  QTest::newRow("a version ends a sentence")<<"needs Python 3.12.~then run"<<list<<dotted<<QStringList{"list: 3.12."};
  QTest::newRow("an address in numbers")<<"ping 10.20.~30.40 now"<<list<<patterns({R"(\b10\.\d+\.\d+\.\d+\b)"})<<QStringList{"list: 10.20. 30.40"};
  QTest::newRow("a name after half a character")<<QStringLiteral("\u2603node17.corp.~invalid now")<<list<<dotted<<QStringList{"list: "+QString(QChar(0xd800))+"node17.corp. invalid"};
  QTest::newRow("a login split in a prompt")<<"jane.~doePnode17:~$ ls"<<name<<account("jane.doe",{})<<QStringList{"name: jane. doePnode17:~$"};
  QTest::newRow("a sentence before a path is no prompt")<<"alices.~Path:/tmp"<<name<<account("alice",{})<<QStringList{};
  QTest::newRow("a prompt before a gap stays one")<<QStringLiteral("mriveraPnode17:~/doc.~a\u00a0b")<<name<<account("mrivera",{})<<QStringList{"name: mriveraPnode17:~/doc."};
  QTest::newRow("a prompt with a split host")<<"mriveraPnode17.corp.~invalid:~$ ls"<<name<<account("mrivera",{})<<QStringList{"name: mriveraPnode17.corp."};
 }
 void aNameSplitAtADotIsFoundWhole() {
  QFETCH(QString,page);QFETCH(QStringList,categories);QFETCH(quickRedact::Sources,sources);QFETCH(QStringList,expected);
  // A "~" between a dot and a letter, on either side; the one of a prompt (":~$") is text.
  QList<RecognizedWord> candidates;static const QRegularExpression gap(QStringLiteral("(?<=\\.)~(?=[A-Za-z0-9])|(?<=[A-Za-z0-9])~(?=\\.)"));
  for(const auto& word:words(page)){
   auto left=word.rect.left();
   // A snowman stands for half a character, which no expression can split.
   for(auto piece:word.text.split(gap)){piece.replace(QChar(0x2603),QChar(0xd800));candidates.append({piece,QRect(left,word.rect.top(),int(piece.size())*8,20),90,word.line});left+=int(piece.size())*8+2;}
  }
  const auto result=quickRedact::find(candidates,categories,sources);
  QCOMPARE(found(candidates,result),expected);QCOMPARE(result.skippedPatterns,QList<int>{});
 }
 // #2941: Tesseract leaves a wider gap beside a dot than PaddleOCR, in a monospaced font still narrower than a letter.
 void aWiderGapBesideADotInAMonospacedFont() {
  const auto read=[](int gap,int width){
   const QList<RecognizedWord> row{{"open",QRect(0,20,56,24),90,0},{"build.",QRect(70,20,84,24),90,0},{"lab.example.org",QRect(154+gap,20,width,24),90,0}};
   return found(row,quickRedact::find(row,{"list"},patterns({R"(\bbuild\.lab\.example\.org\b)"})));};
  QCOMPARE(read(8,212),QStringList{"list: build. lab.example.org"});
  // A letter's width is a space, and in other fonts a space can be as narrow as that gap.
  QCOMPARE(read(14,212),QStringList{});
  QCOMPARE(read(8,170),QStringList{});
 }
 // Neon on #2961: a line's hits that cross no closed gap are not reported a second time, where they would count toward
 // the child's limit and could drop the whole pattern; long words and many gaps stay quick.
 void closedGapsStayCheap() {
  QList<RecognizedWord> candidates;int left=0;
  const auto put=[&](const QString& text,int gap){candidates.append({text,QRect(left,0,int(text.size())*8,20),90,0});left+=int(text.size())*8+gap;};
  put("node17.corp.",2);put("invalid",8);for(int i=0;i<50;++i)put("word"+QString::number(i),8);
  qsizetype hits=0;const quickRedact::PatternMatcher matcher=[&](const QStringList& subjects,const quickRedact::Breaks& breaks,const QStringList& list){
   QList<quickRedact::PatternOutcome> out;
   quickRedact::matchPatterns(subjects,list,[&](quickRedact::PatternOutcome outcome){hits+=outcome.hits.size();out.append(outcome);},breaks);
   return out;
  };
  const auto result=quickRedact::find(candidates,{"list"},patterns({R"(\w+)"}),2000,{},nullptr,matcher);
  // Every word as shown (three of them in the split name), and at most the one that starts right after the gap.
  QCOMPARE(result.matches.size(),52);QVERIFY2(hits<=54,qPrintable(QString::number(hits)));
  // #3244: judged as in pathologicalLinesStayFast, each kind of page apart, by the quicker of two runs. Today's matching
  // takes about 8 times as long on 8 times the page; the one before #2961 took about 60 (words) and 30 (gaps).
  const auto stays=[&](const char* kind,int size,int matches,const std::function<void(int)>& page){
   double whole=1e9,eighth=1e9;
   for(int run=0;run<2;++run)for(const int part:{8,1}){
    candidates.clear();left=0;page(size/part);
    qsizetype found=0;auto& least=part==1?whole:eighth;
    least=qMin(least,cpuMs([&]{found=quickRedact::find(candidates,{"list"},patterns({R"(\bb\b)"}),60000).matches.size();}));
    if(part==1)QCOMPARE(found,matches);
   }
   const auto report=QString("%1: %2 ms, an eighth of it: %3 ms").arg(kind).arg(whole,0,'f',1).arg(eighth,0,'f',1);
   qInfo("%s",qPrintable(report));QVERIFY2(whole<16*eighth,qPrintable(report));
  };
  stays("long words",80000,1,[&](int n){put(QString(n,'a')+'.',2);put("x",8);put(QString(n/2,'a')+"!b.",2);put("x",8);});
  stays("many gaps",20000,20000,[&](int n){for(int i=0;i<n;++i){put("a.",2);put("b",8);}});
 }
 // #2957: small type can read a letter of a secret's name as a capital.
 void aStrayCapitalInASecretsName_data() {
  QTest::addColumn<QString>("name");QTest::addColumn<bool>("secret");
  for(const auto* name:{"wifi_pasSword","wifi_password","DB_PASsWORD","PaSsword","clientSeCret","client_seCret","api_kEy","aPi_key","authToKen","API_T0KEN","db_passw0rd","pa55word","apiKey","clientSecret","dbPassword","DBPassword","wifiPasSwordOld","AP1_KEY","APl_KEY","ap1_key","Ap1Key","apl-key","PR1VATE_KEY","W1FI_KEY","NETW0RK_KEY","MA5TER_KEY","credent1als","api_ key","api _key","pr1vate_ key"})QTest::newRow(name)<<QString(name)<<true;
  for(const auto* name:{"password_lenGth","passwordLength","T0KEN_TTL","t0ken_count","b0ken","tokenTtl","sessionId","userName","publicKey","keyBoard","monKey","compassWorld","PUBL1C_KEY","PUBLlC_KEY","public_ key","public _key","key5","sort_ key","apple_key","MAP1_KEY","APl_KEY_FlLE","AP1_KEY_TT1","AP1_KEY_PREF1X","AP1_KEY_EXP1RY","APl_KEY_VERSlON","api key_count"})QTest::newRow(name)<<QString(name)<<false;
  for(const QString name:{"REC0VERY","APP_5ETUP","APP_5DK"})QTest::newRow(qPrintable(name))<<name+"_KEY"<<true;
  QTest::newRow("a one and a D")<<QString("API")+"_KEY_1D"<<true;
  QTest::newRow("publishable")<<QString("PUBL1SHABLE_")+"AP1_KEY"<<false;
  for(const QString last:{"ROTAT1ON","P1ACEHOLDER","1EN","A1G","H0ST","M0DE","U5ERNAME","DAY5","5TRENGTH"})QTest::newRow(qPrintable(last))<<"AP1_KEY_"+last<<false;
 }
 void aStrayCapitalInASecretsName() {
  QFETCH(QString,name);QFETCH(bool,secret);
  const auto candidates=words(name+" = hK7mQ2xR9v");
  const auto result=found(candidates,QStringList{"key"});
  QCOMPARE(!result.isEmpty(),secret);
  if(secret)QVERIFY2(result.first().contains("hK7mQ2xR9v"),qPrintable(result.first()));
 }
 // #2991: a secret's name read in two at its underscore, a split's gap (3 px) or a word space (8 px) apart.
 void aSecretsNameReadInTwo_data() {
  QTest::addColumn<QString>("left");QTest::addColumn<QString>("right");QTest::addColumn<int>("gap");QTest::addColumn<bool>("secret");
  for(const auto& [left,right]:{std::pair{"api_","key="},{"api","_key="},{"ap1_","key="},{"pr1vate_","key:"},{"+api_","key="},{"“api_","key="}})QTest::addRow("%s %s",left,right)<<QString(left)<<QString(right)<<3<<true;
  for(const auto& [left,right]:{std::pair{"public_","key="},{"sort_","key="},{"api","key_count="}})QTest::addRow("%s %s",left,right)<<QString(left)<<QString(right)<<3<<false;
  for(const auto& [left,right]:{std::pair{"private","_key="},{"-api","+_key="}})QTest::addRow("%s and %s",left,right)<<QString(left)<<QString(right)<<8<<false;
  QTest::newRow("a diff's next line")<<"api_"<<"+key="<<3<<false;
  QTest::newRow("a quoted name beside a word")<<"account"<<"\"_key\":"<<3<<false;
 }
 void aSecretsNameReadInTwo() {
  QFETCH(QString,left);QFETCH(QString,right);QFETCH(int,gap);QFETCH(bool,secret);
  const auto value=right+"hK7mQ2xR9v";
  const auto row=[&](QPoint at){return QList<RecognizedWord>{{left,QRect(100,0,int(left.size())*8,20),90,0},{value,QRect(at,QSize(int(value.size())*8,20)),90,0}};};
  const QPoint beside(100+int(left.size())*8+gap,0);
  QCOMPARE(found(row(beside),QStringList{"key"}).join(' ').contains("hK7mQ2xR9v"),secret);
  // On another row, read as the same line beside the taller text of another window, it is a name of its own.
  for(const QPoint at:{QPoint(0,14),beside+QPoint(0,14)}){
   auto rows=row(at);rows.append({"Draft",QRect(600,0,120,40),90,0});
   QVERIFY(!found(rows,QStringList{"key"}).join(' ').contains("hK7mQ2xR9v"));
  }
 }
 // #2955: beside the taller text of another window, two rows of a log can be read as one line. The next row's status then
 // stands between a status and its size (boxes from a Mint desktop picture).
 void aStatusOfTheNextRowBeforeTheSize() {
  const QList<RecognizedWord> page{{"Draft",QRect(687,254,34,25),99,0},{"of",QRect(720,254,13,25),99,0},{"the",QRect(732,254,22,25),99,0},{"spring",QRect(753,254,38,25),99,0},{"letter",QRect(790,254,39,25),99,0},{"09:50",QRect(952,233,32,21),99,0},{"[21/Dec/2026:22:32:51]",QRect(1126,252,132,16),99,0},
   {"\"GET",QRect(1265,252,22,16),99,0},{"/index",QRect(1294,252,36,16),99,0},{"HTTP/1.1\"",QRect(1337,252,54,16),99,0},{"200",QRect(1396,252,19,16),99,0},{"55639",QRect(1420,252,30,16),99,0},{"200",QRect(1414,265,17,16),99,0},{"Brackwater",QRect(192,279,64,21),99,0}};
  QCOMPARE(found(page,QStringList{"phone"}),QStringList{});
 }
 // Neon on #2961: a phone number that wraps right after a request.
 void aPhoneThatWrapsAfterARequest() {
  QCOMPARE(found(words("\"GET /call HTTP/1.1\" 202 | 555 0143 was our number. | called on Friday nights."),QStringList{"phone"}),QStringList{"phone: 202 555 0143"});
 }
 // Neon on #2961: a request in one pane, a phone number on the same row of the next.
 void aPhoneInThePaneBesideARequest() {
  const auto page=[](int gap){return QList<RecognizedWord>{{"\"GET",QRect(0,0,32,20),90,0},{"/a",QRect(40,0,16,20),90,0},{"HTTP/1.1\"",QRect(64,0,72,20),90,0},{"202",QRect(136+gap,0,24,20),90,0},{"5550143",QRect(168+gap,0,56,20),90,0}};};
  QCOMPARE(found(page(8),QStringList{"phone"}),QStringList{});
  QCOMPARE(found(page(300),QStringList{"phone"}),QStringList{"phone: 202 5550143"});
 }
 // #2921: an address in small type whose domain was read in pieces. "~" stands for a gap of 3 px in a line 20 px high,
 // a space for one of 8 px.
 void aDomainReadInPieces_data() {
  QTest::addColumn<QString>("line");QTest::addColumn<QStringList>("expected");
  QTest::newRow("two pieces")<<"to nadia@examp~le.org today"<<QStringList{"email: nadia@examp le.org"};
  QTest::newRow("four pieces")<<"ashgrove@nor~thmail.~examp~le"<<QStringList{"email: ashgrove@nor thmail. examp le"};
  QTest::newRow("a hyphen of its own")<<"nadia@maple~-~post.com"<<QStringList{"email: nadia@maple - post.com"};
  QTest::newRow("pieces after a bare @")<<"jonas@~ex~ample.net,"<<QStringList{"email: jonas@ ex ample.net,"};
  QTest::newRow("an ending in two pieces")<<"wren@tidewa~ter.co~.uk"<<QStringList{"email: wren@tidewa ter.co .uk"};
  QTest::newRow("an ending that lost its last letter")<<"wren@maple-pos~t.co~m."<<QStringList{"email: wren@maple-pos t.co m."};
  QTest::newRow("the next word stays out")<<"nadia@examp~le.org~kai.net"<<QStringList{"email: nadia@examp le.org"};
  QTest::newRow("a whole address stops there")<<"ada@example.org~kai.net"<<QStringList{"email: ada@example.org"};
  // Neon on #3003.
  QTest::newRow("a whole address with another ending")<<"support@put.gd~studio.dev"<<QStringList{"email: support@put.gd"};
  QTest::newRow("a dot put back too early")<<"alice@acmecom~pany.com"<<QStringList{"email: alice@acmecom pany.com"};
  QTest::newRow("an ending that lost its last letter in two pieces")<<"wren@maple-post.co~m."<<QStringList{"email: wren@maple-post.co m."};
  QTest::newRow("a country after a dot")<<"wren@tidewa~ter.co.~uk"<<QStringList{"email: wren@tidewa ter.co. uk"};
  QTest::newRow("capitals")<<"WREN@MAPLE-POS~T.CO~M."<<QStringList{"email: WREN@MAPLE-POS T.CO M."};
  QTest::newRow("a country in capitals")<<"WREN@TIDEWA~TER.CO.~UK"<<QStringList{"email: WREN@TIDEWA TER.CO. UK"};
  QTest::newRow("a country's dot of its own")<<"wren@tidewa~ter.~co.~uk"<<QStringList{"email: wren@tidewa ter. co. uk"};
  QTest::newRow("a piece with a capital")<<"nadia@my~Dev~s.io"<<QStringList{"email: nadia@my Dev s.io"};
  for(const auto* line:{"nadia@harb~or.in~fo","nadia@harb~or.in~valid","nadia@harb~or.cl~oud","nadia@harb~or.si~te","nadia@north~ern~-post.com","nadia@north~ern~-post.in~fo"})
   QTest::newRow(line)<<QString(line)<<QStringList{"email: "+QString(line).replace('~',' ')};
  QTest::newRow("a piece cut at its hyphen")<<"nadia@map~le-~post.com"<<QStringList{"email: nadia@map le- post.com"};
  for(const auto* line:{"use~deploy@planet~for~go.dev","use~deploy@planet~for~x.com","use~deploy@planet~v1.2~studio.dev","see~deploy@planet~e.g.~studio.dev","copy~deploy@planet~for~.env.example","grep~mei@laptop~for~.pl","ask~mei@laptop~first.~At~noon",
    "ask~mei@laptop~first.~IT~works","ask~dev@box~first.~EU~rules","ask~mei@laptop~first.~it~works","see~deploy@planet~e.g.~in~docs","see~deploy@planet~e.g.~go.dev","use~deploy@planet~v1.2.~studio.dev","use~deploy@planet~v1.2~go.dev"})
   QTest::newRow(line)<<QString(line)<<QStringList{};
  QTest::newRow("a real space")<<"mei@laptop studio.dev"<<QStringList{};
  QTest::newRow("a host before ordinary words")<<"ask~mei@laptop~about~it."<<QStringList{};
  QTest::newRow("a mention")<<"ping~@milo~then~see~example.com"<<QStringList{};
  QTest::newRow("a host, a word and a domain")<<"use~deploy@planet~for~studio.dev"<<QStringList{};
  QTest::newRow("a host, a word and a domain in pieces")<<"use~deploy@planet~for~studio.~dev"<<QStringList{};
  QTest::newRow("a host in pieces, a word and a domain")<<"move~noor@~macbook~to~harbor.invalid"<<QStringList{};
  QTest::newRow("a version, a sentence's end and a domain")<<"run~react@next~first.~studio.dev"<<QStringList{};
 }
 void aDomainReadInPieces() {
  QFETCH(QString,line);QFETCH(QStringList,expected);
  QList<RecognizedWord> row;int x=20;QString word;
  const auto put=[&](int gap){row.append({word,QRect(x,0,int(word.size())*8,20),90,0});x+=int(word.size())*8+gap;word.clear();};
  for(const auto c:std::as_const(line)){if(c=='~')put(3);else if(c==' ')put(8);else word+=c;}
  put(0);
  QCOMPARE(found(row,QStringList{"email"}),expected);
 }
 // #3002: a short word after a host, with the sentence going on, is no country's ending that lost its dot.
 void aHostBeforeAShortWord() {
  for(const auto* line:{"ask mei@thinkpad to restart it","eslint@canary is broken","ASK MEI@THINKPAD TO RESTART IT","run react@next in the shop","is kai@nas on or off","run vite@latest test again","RUN VITE@LATEST TEST AGAIN","mei@laptop at @milo","mei@laptop at 14:00"})
   QVERIFY2(found(words(line),QStringList{"email"}).isEmpty(),line);
  // At the end of a line, in a column or before a mark it can be one, and "com" is no word.
  for(const auto* line:{"write to luca@posta it","luca@posta it ~~~~ Hello there","write to luca@posta it | today","luca@posta it - Rossi","ada@example com said so","ada@example uk said so","hans@firma de bitte"})
   QCOMPARE(found(words(line),QStringList{"email"}).size(),1);
  // A lost dot's gap of 2 px before a gap of 14 px, then before one of 8 px, which is too close to a sentence's.
  auto close=words("luca@posta it said");close[1].rect.translate(-6,0);
  QCOMPARE(found(close,QStringList{"email"}),QStringList{"email: luca@posta it"});
  close[2].rect.translate(-6,0);
  QVERIFY(found(close,QStringList{"email"}).isEmpty());
  // The height counts from the word with the "@": the boxes of small letters are lower.
  const QList<RecognizedWord> low{{"kai@nas",QRect(24,0,56,14),90,0},{"on",QRect(84,5,16,8),90,0},{"or",QRect(107,5,14,8),90,0}};
  QVERIFY(found(low,QStringList{"email"}).isEmpty());
 }
 // Two rows of a window can share a line; a dash between words stands further off than a hyphen.
 void aHostAndADomainInTwoRowsOrAtADash() {
  const QList<RecognizedWord> rows{{"deploy@planet",QRect(20,0,104,20),90,0},{"studio.dev",QRect(40,26,80,20),90,0}};
  QCOMPARE(found(rows,QStringList{"email"}),QStringList{});
  const QList<RecognizedWord> dash{{"deploy@planet",QRect(20,0,104,20),90,0},{"-",QRect(128,0,8,20),90,0},{"studio.dev",QRect(140,0,80,20),90,0}};
  QCOMPARE(found(dash,QStringList{"email"}),QStringList{});
 }
 // #2954: an address in small type that lost its last dot, or whose "@" was read as "(@".
 void anAddressWithoutItsLastDot_data() {
  QTest::addColumn<QString>("page");QTest::addColumn<QStringList>("expected");
  QTest::newRow("in an inbox")<<"Nadia ivo.penhallow@lab.example Room | Silas petra.quilfeather@mailexample Minutes"<<QStringList{"email: ivo.penhallow@lab.example","email: petra.quilfeather@mailexample"};
  QTest::newRow("alone")<<"to ada@harborinvalid, liv7@maple-postcom and <kai_l@examplecom>; mailto:ivo@hillsideedu."<<QStringList{"email: ada@harborinvalid,","email: liv7@maple-postcom","email: <kai_l@examplecom>;","email: mailto:ivo@hillsideedu."};
  QTest::newRow("a first and last name before a network")<<"noor.hollis@brightmailnet noor@brightmailnet"<<QStringList{"email: noor.hollis@brightmailnet"};
  QTest::newRow("in a list of addresses")<<"ada@fernpost.de Room | kai@fernpostde Lunch | liv@quillmail.io Minutes | noor@quillmailio Keys | web@canary here | web@studios here"<<QStringList{"email: ada@fernpost.de","email: kai@fernpostde","email: liv@quillmail.io","email: noor@quillmailio"};
  QTest::newRow("in a list beside one address")<<"ada@fernpost.de | kai@fernpostde"<<QStringList{"email: ada@fernpost.de"};
  QTest::newRow("prompts")<<"mei@telecom:~$ ls | [mei@telecom ~]$ ls | mei@telecom ~ % ls | mei@telecom /srv $ ls | mei@telecom > ls | mei@telecom :~$ ls | mei@prodorg ~ % ls | mei@prodorg /srv $ ls | mei@prodorg :~$ ls | mei@prodorg ❯ ls"<<QStringList{};
  QTest::newRow("packages, units and hosts")<<"react@canary vite@latest @types/node@24.1.0 @scope/com wg-quick@home getty@tty1.service git@github.com:ada/site.git root@web01 ada@laptop web@sha256:0f3a"<<QStringList{};
  QTest::newRow("a list of packages after two addresses")<<"ada@mail.example | liv@mail.example | react@canary | vite@latest | root@web01 | ada@laptop | admin@telecom | user@1000.service | getty@tty1.service | wg-quick@homenet"<<QStringList{"email: ada@mail.example","email: liv@mail.example"};
  QTest::newRow("an at sign read with a bracket")<<"elsa(@kelpmail.eu nadia_holl(@maple-post.com, silas(@northmail.example"<<QStringList{"email: elsa(@kelpmail.eu","email: nadia_holl(@maple-post.com,","email: silas(@northmail.example"};
  QTest::newRow("prices and numbers beside an address")<<"petra@mailexample $49.00 | petra@mailexample #123"<<QStringList{"email: petra@mailexample","email: petra@mailexample"};
  QTest::newRow("a prompt with a folder's name")<<"mei@prodorg docs % ls | mei@prodorg big docs $ ls"<<QStringList{};
  QTest::newRow("git's own account")<<"git clone git@prodorg | ssh git@buildcom"<<QStringList{};
  QTest::newRow("units and images are no list of addresses")<<"getty@tty1.service, x | getty@tty2.service, x | wg-quick@homenet x | icon@2x.png x | logo@2x.png x | ada@studio x"<<QStringList{};
  // #3220: and its last dot as a comma.
  QTest::newRow("a bracket and a comma")<<"ada@sparrowpass.example x | abernathy(@sparrowpass,example x | leif(@hazelmoor.test x"<<QStringList{"email: ada@sparrowpass.example","email: abernathy(@sparrowpass,example","email: leif(@hazelmoor.test"};
  QTest::newRow("a call with two arguments")<<"ada@sparrowpass.example x | set(@Param,id x | run(@Nullable,test x"<<QStringList{"email: ada@sparrowpass.example"};
  QTest::newRow("a call's annotation")<<"run(@javax.annotation.Nullable String) get(@Param url(@import.css) require(@app.js) open(@file.py) import(@my.dev)"<<QStringList{};
 }
 void anAddressWithoutItsLastDot() {
  QFETCH(QString,page);QFETCH(QStringList,expected);
  const auto candidates=words(page);
  QCOMPARE(found(candidates,quickRedact::find(candidates,{"email"},{})),expected);
 }
 // #3001: a spelling line under an address: its dot is read as a comma, or the end of its domain is misread.
 void anAddressUnderASpellingLine_data() {
  QTest::addColumn<QString>("page");QTest::addColumn<QStringList>("expected");
  const auto rows=[](const QString& page,const QStringList& matches){QTest::newRow(qPrintable(page))<<page<<matches;};
  const QString list=QStringLiteral("ada@mail.example Cork | liv@post.example.org Porto | ");const QStringList both{"email: ada@mail.example","email: liv@post.example.org"};
  // A comma before a known ending, anywhere on the page.
  rows("write to noor@mail,example or <kai.h@post,org>; today",{"email: noor@mail,example","email: <kai.h@post,org>;"});
  rows(QStringLiteral("noor@mail，example kai@north、post、com"),{QStringLiteral("email: noor@mail，example"),QStringLiteral("email: kai@north、post、com")});
  rows("mei@laptop,de mei@laptop,paid react@18,2 mei@laptop,example.net/a mei@laptop, com git@host,company",{});
  rows("noor@mail,example, <kai.h@post,org>, today",{"email: noor@mail,example,","email: <kai.h@post,org>,"});
  // In a column of addresses: what was read in place of its endings, or a known ending after another comma.
  for(const auto* word:{"noor@ualexauple","dunmore@vexevexampleorq","corinthistledoww@nothumailexauple","noor@mailexampplle","kai@post,example.com","noor.h@post,exanple.orq","n,hollis@mailexanple","(noor@mailexauple)","noor@mailexauple,","(noor@mailexauple),","noor@post,.example","noor@north-mailexauple","noor@..mailexauple"})
   rows(list+word+" Riga",both+QStringList{QStringLiteral("email: ")+word});
  rows("noor@mailexauple Riga | "+list+"kai@postexauple",QStringList{"email: noor@mailexauple"}+both+QStringList{"email: kai@postexauple"});
  rows("ada@web.de Cork | liv@post.de Porto | noor@web,de Riga | kai@web,fr Riga | eva@web,paid Riga",{"email: ada@web.de","email: liv@post.de","email: noor@web,de","email: kai@web,fr"});
  // Any other ending has to be the column's own.
  rows("ada@web.ro Cork | liv@post.ro Porto | noor@web,ro Riga | kai@web,ar Riga",{"email: ada@web.ro","email: liv@post.ro","email: noor@web,ro"});
  // Its ending may stand anywhere in the column, the two addresses close by.
  rows("ada@web.ro Cork | liv@post.com Porto | a | b | c | d | e | f | noor@web,ro",{"email: ada@web.ro","email: liv@post.com"});
  rows("ada@web.ro Cork | a | b | c | d | e | f | liv@post.com Porto | kai@post.com Riga | noor@web,ro",{"email: ada@web.ro","email: liv@post.com","email: kai@post.com","email: noor@web,ro"});
  // An address whose dot was read as a comma counts for the column.
  rows("ada@mail,example Cork | liv@post,example Porto | noor@mailexauple Riga",{"email: ada@mail,example","email: liv@post,example","email: noor@mailexauple"});
  // Hosts, mentions, versions, prompts and notes in such a column are none.
  for(const auto* word:{"mei@laptop","mei@unicorn","mei@exampler","mei@greendimple","mei@thinkpad","mei@buildstation","@noor","eslint@canary","eslint@canary,eslint","mei@workstation,Cork","react@18.2.0","vite@7.0.1-beta.2","vite@7.0.1-example","git@mailexauple","git@thinkpad:docs","mei@mailexauple:~$ ls","mei@mailexauple ~ % ls","3 @ 4.50","252@mailexauple","paid","mailexauple"})
   rows(list+word,both);
  rows("ada@post.net Cork | liv@mail.net Porto | eslint@canary,eslint",{"email: ada@post.net","email: liv@mail.net"});
  rows("ada@post.net Cork | liv@mail.net Porto | mei@a.box-b-magnat | mei@workstation-new | backup@nightly.socket",{"email: ada@post.net","email: liv@mail.net"});
  rows("ada@post.net Cork | liv@mail.net Porto | mei@app,new",{"email: ada@post.net","email: liv@mail.net"});
  rows("ada@post.org Cork | liv@mail.org Porto | mei@1build-org | mei@projector",{"email: ada@post.org","email: liv@mail.org"});
  rows("ada@post.dev Cork | liv@mail.dev Porto | vite@7.0.1-dev | vite@1.0-beta-dev",{"email: ada@post.dev","email: liv@mail.dev"});
  rows("ada@post.dev Cork | liv@mail.dev Porto | noor@.dev | noor@..dev",{"email: ada@post.dev","email: liv@mail.dev"});
  rows("ada@post.test Cork | liv@mail.test Porto | mei@build-test | mei@build-tests | noor@mailtesf",{"email: ada@post.test","email: liv@mail.test","email: noor@mailtesf"});
  // Two addresses or more, and close by.
  rows("ada@mail.example Cork | noor@mailexauple Riga",{"email: ada@mail.example"});
  rows("ada@mail.example Cork | Porto liv@post.example.org | noor@mailexauple Riga",both);
  rows(list+"a | b | c | d | e | f | g | h | i | j | noor@mailexauple",both);
  // The addresses must stand at the word's own edge, not elsewhere on the page.
  rows("Cork ada@mail.example | Porto liv@post.example.org | noor@mailexauple Riga",both);
  // Numbers beside mentions are no addresses, so theirs is no column of addresses.
  rows("252@dalia.example Cork | 118@milo.example Porto | noor@mailexauple Riga",{"email: 252@dalia.example","email: 118@milo.example"});
  // Two addresses that got their dot back are a guess themselves, and no column for a third.
  rows("ada@mailexample Cork | liv@northexample Porto | noor@mailexauple Riga",{"email: ada@mailexample","email: liv@northexample"});
 }
 void anAddressUnderASpellingLine() {
  QFETCH(QString,page);QFETCH(QStringList,expected);
  const auto candidates=words(page);
  QCOMPARE(found(candidates,quickRedact::find(candidates,{"email"},{})),expected);
 }
 // #3220: a column of different names at one domain, whose last dot recognition lost, so none was read whole.
 void aColumnOfOneDomainShowsItsAddresses() {
  const QStringList email{"email"};
  const auto all=[](const QStringList& column){QStringList out;for(const auto& word:column)out.append("email: "+word);return out;};
  // The ending shows in one row, after a dot or a comma, or in most rows as a longer one.
  for(const auto& column:{QStringList{"hugo74@windmerefr","leif@windmere,fr","kaja@windmeref","rosa.t@windueret"},QStringList{"anton96@mossmailnet","odile38@mossmalnet","liv@mossmailnet","mei@mossmainet"},
    QStringList{"ada@northmailtest","liv@brightmailtest","mei@harborposttest"}})
   QCOMPARE(found(words(column.join(" Cork | ")),email),all(column));
  // One name again and again, two names, hosts, versions, and words that end like a domain are no such column.
  for(const auto& column:{QStringList{"ada@webserver","liv@webserver","mei@webserver","kai@webserver"},QStringList{"ada@intranet","liv@intranet","mei@intranet"},QStringList{"ada@warehouse","liv@warehouse","mei@warehouse"},
    QStringList{"ada@build-test","liv@build-test","mei@build-test"},QStringList{"deploy@mossmailnet","deploy@mossmailnet","deploy@mossmailnet"},QStringList{"ada@mossmailnet","liv@mossmailnet"},QStringList{"vite@7.0.1-latest","jest@8.1.0-latest","babel@9.2.2-latest"},
    QStringList{"ada@windmerefr","liv@windmerefr","mei@windmerefr"},
    QStringList{"ada@workstation,de","liv@workstation,us","mei@workstation,be","kai@workstation,fr"},
    QStringList{"ada@workstation,test","liv@workstation,info","mei@workstation,de","kai@workstation,fr"},
    QStringList{"ada@workstation,ca","liv@workstation,wa","mei@workstation,pa","kai@workstation,ga"},QStringList{"ada@workstation,at","liv@workstation,a1","mei@workstation,a2"},
    QStringList{"ada@workstation,test","liv@workstation,west","mei@workstation,best","kai@workstation,rest"}})
   QCOMPARE(found(words(column.join(" Cork | ")),email),QStringList{});
  // A mail header's message identifiers are none either, and many other addresses above hide no column.
  QCOMPARE(found(words("Message-ID: <CAF5x9q2@mail.outpost.net> | In-Reply-To: <xyz@mail.outpost.net> | References: <pqr@mail.outpost.net>"),email),QStringList{});
  QStringList many;for(char a='a';a<'k';++a)for(char b='a';b<'k';++b)many.append(QStringLiteral("ada@%1%2%1%2%1%2%1%2.example").arg(QLatin1Char(a)).arg(QLatin1Char(b)));
  const QStringList last{"hugo74@windmerefr","leif@windmere,fr","kaja@windmeref"};
  QCOMPARE(found(words((many+last).join(" | ")),email).last(3),all(last));
  // A login at the company's own host stays readable, and with the ending as a word of its own it is an address. Only on a
  // page read without its spelling lines: with one, an address can lose its whole ending.
  quickRedact::Sources clean;clean.spellingLinesOut=true;
  const auto logins=words("hugo74@windmere.fr | mei@windmere | leif@windmere.fr | rosa@windmere from | kaja@windmere.fr"),ended=words("hugo74@windmere.fr | mei@windmere fr | leif@windmere.fr | kaja@windmere.fr");
  QCOMPARE(found(logins,quickRedact::find(logins,email,clean)),(QStringList{"email: hugo74@windmere.fr","email: leif@windmere.fr","email: kaja@windmere.fr"}));
  QVERIFY(found(ended,quickRedact::find(ended,email,clean)).join(' ').contains("mei@windmere"));
  QCOMPARE(found(logins,email).size(),5);
  // Elsewhere on the page the same words are no column.
  QCOMPARE(found(words("ada@mossmailnet Cork | Porto liv@mossmailnet | Riga Turin mei@mossmailnet"),email),QStringList{});
 }
 // #3220: a garbled domain in a column where a whole address shows the same one, and the ending's ".i" read as "j".
 void aColumnShowsAGarbledDomain() {
  const QStringList email{"email"};
  const auto page=[](const QStringList& column){return words(column.join(" Cork | "));};
  const auto all=[](const QStringList& column){QStringList out;for(const auto& word:column)out.append("email: "+word);return out;};
  for(const auto& column:{QStringList{"ada@saltmarsh.invalid","silas@saltmarsh.invalid","liv@saltmarshinvl","mei@saltnarshjnvald","kai@saltmarsh,lnvaid"},QStringList{"ada@rowanporchjnvalid","liv@rwanporchjnvalid","kai@rowanporchjnvalid","mei@rowanporchjnyalid"},QStringList{"ada@mossmailjt","liv@mossmailjit","mei@mossmaljit"},QStringList{"ada@mail.net","liv@post.net","mei@saltmarshtest","kai@saltmarsh,test"}})
   QCOMPARE(found(page(column),email),all(column));
  // The company's own name as a host, another host and hosts with a hyphen are none, and neither is a dojo.
  QCOMPARE(found(words("ada@saltmarsh.test Cork | hugo@saltmarsh.test Riga paid | liv@saltmarsh | mei@workstation | kai@saltmarsh-nas | silas@saltmarsh-de"),email),(QStringList{"email: ada@saltmarsh.test","email: hugo@saltmarsh.test"}));
  QCOMPARE(found(page({"ada@codingdojo","liv@codingdojo","mei@codingdojo"}),email),QStringList{});
  QCOMPARE(found(page({"ada@mail.net","liv@post.net","vite@v2latest","mei@contest","mei@protest","mei@unittest"}),email),(QStringList{"email: ada@mail.net","email: liv@post.net"}));
  // Nor are other hosts with the company's name, files at it, or short hosts in "jo". With a third name there the column of one domain counts.
  for(const auto* end:{"net","io","org"}){
   const QStringList whole{QStringLiteral("ada@saltmarsh.%1").arg(end),QStringLiteral("hugo@saltmarsh.%1").arg(end)};
   for(const auto* host:{"ada@saltmarsh1","ada@saltmarshdb","ada@saltmarshnas","ada@saltmarsh,yes","ada@saltmarsh.png","ada@saltmarsh.ico","mei@navajo","mei@tojo"})
    QCOMPARE(found(page(whole+QStringList{host}),email).join('|'),all(whole).join('|'));
  }
  // A line that ends in the middle of a domain joins the next one.
  QCOMPARE(found(words("ada@mail.net Cork | hugo@post.net Riga | kai@build-test | .com paid"),email),(QStringList{"email: ada@mail.net","email: hugo@post.net","email: kai@build-test .com"}));
  // Nor does a domain count outside its column.
  QCOMPARE(found(words("ada@saltmarsh.test Cork | hugo@saltmarsh.test Riga | Porto paid liv@saltmarshtst"),email),(QStringList{"email: ada@saltmarsh.test","email: hugo@saltmarsh.test"}));
 }
 // #3181: the number of the cell before it read as part of an address. A letter is 8 wide here, so "268" moves the word 24 left.
 void anAddressWithANumberReadInFront() {
  const QStringList email{"email"};
  const auto column=[](const QStringList& rows){
   QList<RecognizedWord> out;int line=0;
   for(const auto& text:rows){int digits=0;while(text.at(digits).isDigit())++digits;out.append({text,QRect(200-digits*8,line*30,int(text.size())*8,20),90,line});out.append({"Cork",QRect(600,line*30,32,20),90,line});++line;}
   return out;};
  const auto all=[](const QStringList& rows){QStringList out;for(const auto& row:rows)out.append("email: "+row);out.sort();return out;};
  const auto sorted=[](QStringList list){list.sort();return list;};
  // Beside two whole addresses, one of them with a number too.
  const QStringList rows{"noor@papermoon.example","41emil@papermoon.example","346liv_silverton@papermoon,exale"};
  QCOMPARE(sorted(found(column(rows),email)),all(rows));
  // Also with a border or a short word right before the number.
  auto page=column(rows);page.insert(4,{"|",QRect(168,60,4,20),90,2});
  QCOMPARE(sorted(found(page,email)),all(rows));
  // A host with a number in front stays a host.
  QCOMPARE(found(column({"noor@papermoon.example","emil@papermoon.example","346liv@workstation","12mei@papermoon"}),email),(QStringList{"email: noor@papermoon.example","email: emil@papermoon.example"}));
 }
 // #2921: a domain read in pieces, in a column of addresses. A space on this page is 8 wide.
 void anAddressWithItsDomainInPieces_data() {
  QTest::addColumn<QString>("row");QTest::addColumn<QStringList>("expected");
  const auto row=[](const QString& text,const QStringList& matches){QTest::newRow(qPrintable(text))<<text<<matches;};
  // The dot as a space, with a comma, and with letters misread too.
  for(const auto* text:{"emil@papermoon example.org","emil@papermoon, example.org","emil@papermeon exauple.orq","emil@paper moon example org","emil@papermoon exampleorg,","emil@papermoon example",
   // Where the first pieces look like an address by themselves, or nearly like the domain.
   "emil@papermoon example org","emil@papermoon ex ample.org","emil@papermoon example.or g","emil@papermoon exam ple.org","emil@ papermoon example.org"})row(text,{QStringLiteral("email: ")+text});
  // A sentence after a mention or a prompt, another domain, and the domain's words in the next column.
  for(const auto* text:{"emil@papermoon next week","emil@papermoon tells","emil@workstation example.org","emil@workstation: ls","ask@noor example.org","emil@papermoon   example.org","emil@papermeon example.com"})row(text,{});
  // A number after an address that only lost its dots.
  row("emil@papermoonexampleorg 1",{"email: emil@papermoonexampleorg"});
  row("emil@papermeonexampleorg 12",{"email: emil@papermeonexampleorg"});
 }
 void anAddressWithItsDomainInPieces() {
  QFETCH(QString,row);QFETCH(QStringList,expected);
  QList<RecognizedWord> page;int line=0;
  for(const auto& text:{QStringLiteral("noor@papermoon.example.org"),row,QStringLiteral("liv@papermoon.example.org")}){
   int x=40;for(const auto& word:text.split(' ')){if(!word.isEmpty())page.append({word,QRect(x,line*30,int(word.size())*8,20),90,line});x+=int(word.size()+1)*8;}
   ++line;
  }
  auto actual=found(page,{"email"});actual.sort();
  expected<<"email: noor@papermoon.example.org"<<"email: liv@papermoon.example.org";expected.sort();
  QCOMPARE(actual,expected);
 }
 // A domain whose first piece ends like a country's ("rowanporch" as rowanpor.ch).
 void anAddressInPiecesThatEndsLikeACountry() {
  const auto rows=QStringList{"noor@rowanporch.example.org","emil@rowanporch example.org","liv@rowanporch.example.org"};
  QCOMPARE(found(words(rows.join(" | ")),{"email"}),(QStringList{"email: "+rows.at(0),"email: "+rows.at(1),"email: "+rows.at(2)}));
 }
 // The domains of the column count, not those of a long list before it.
 void anAddressInPiecesBelowOtherAddresses() {
  QStringList rows;for(int i=0;i<70;++i)rows.append(QStringLiteral("%1@rowanporch%2.example").arg(QStringList{"ada","kai","mei","liv","noor"}.at(i%5),QString(QChar('a'+i%26))+QChar('a'+i/26)));
  QList<RecognizedWord> page;int line=0;
  const auto add=[&](const QString& text,int left){int x=left;for(const auto& word:text.split(' ')){page.append({word,QRect(x,line*30,int(word.size())*8,20),90,line});x+=int(word.size()+1)*8;}++line;};
  for(const auto& text:std::as_const(rows))add(text,40);
  for(const auto* text:{"noor@papermoon.example.org","emil@papermoon example.or g","liv@papermoon.example.org"})add(QString::fromLatin1(text),600);
  QVERIFY(found(page,{"email"}).contains("email: emil@papermoon example.or g"));
 }
 // #3225: a table's border read as "_", "—" or "|" in front of an address, which is whole, or lost its last dot, or stands in a column.
 void anAddressWithABorderReadInFront() {
  const QStringList email{"email"};
  for(const auto* word:{"_ada.vale@mail.example","__liv@mail.example","\u2014_mei@mail.example","\u2014__kai@mail.example","_ada@mail,example","_ada@mailexample","|ada@mail,example","|_ada@mail.example","(_ada@mail,example)"})
   QCOMPARE(found(words(QStringLiteral("Cork %1 paid").arg(QString::fromUtf8(word))),email),QStringList{"email: "+QString::fromUtf8(word)});
  const QStringList column{"_hugo74@windmerefr","leif@windmere,fr","\u2014_kaja@windmeref"};
  QCOMPARE(found(words(column.join(" Cork | ")),email),(QStringList{"email: "+column.at(0),"email: "+column.at(1),"email: "+column.at(2)}));
  // In a column: with more of them in front too, and the row above ends in a word of its own.
  QCOMPARE(found(words("ada@mail.example Cork | liv@mail.example Porto | ___mei@mail.example Riga | __kai@mail,example Faro"),email),(QStringList{"email: ada@mail.example","email: liv@mail.example","email: ___mei@mail.example","email: __kai@mail,example"}));
  // Names that really start with one are no addresses without a domain, and none starts at a "_" inside a word.
  for(const auto* word:{"_ada@intranet","__init__","_invoice_paid.py","_vite@7.0.1","_react@latest","_icon@2x.png","_user@1000.service","=_ada@mail.example"})
   QCOMPARE(found(words(QStringLiteral("Cork %1 paid").arg(word)),email),QStringList{});
 }
 // #3180: an address read as two or three words around its "@", or with the "@" read as a letter. A space on
 // this page is 8 wide; "~" sets the next word 3 off and "=" sets it 6 off.
 void anAddressWithoutItsAtSign_data() {
  QTest::addColumn<QString>("page");QTest::addColumn<QStringList>("expected");
  const auto rows=[](const QString& page,const QStringList& matches){QTest::newRow(qPrintable(page))<<page<<matches;};
  const QString list=QStringLiteral("ada@mail.example some more plain words | liv@post.example.org some more plain words | ");const QStringList both{"email: ada@mail.example","email: liv@post.example.org"};
  for(const auto* word:{"noor~@~mail.example","noor~@~mail,example","noor@~mail,example","noor~@mail,example","noor~@~mailexample","|noor~@~post,example.org","__noor.h~@mail,example","(noor~@~mail.example),","noor~@~web.com","noor=@mail,example","noor~@web~example","noor@~web.~org"})
   rows(list+word+" Riga",both+QStringList{QStringLiteral("email: ")+QString(word).replace('~',' ').replace('=',' ')});
  // A name no sentence has may stand a little further off.
  rows(list+"noor.h=@~mail,example Riga",both+QStringList{"email: noor.h @ mail,example"});
  // Split addresses make the column too.
  rows("ada~@~mail.example some more plain words | liv~@~post.example some more plain words | noor~@~web,example Riga",{"email: ada @ mail.example","email: liv @ post.example","email: noor @ web,example"});
  // The "@" as a letter or digit, before a domain of the column.
  for(const auto* word:{"noorQmail.example","noor.hcpost.example.org","noor-hollisapost.example.org","noor0mail.example","noorGmailexample","noorepost.exanple.orq"})
   rows(list+word+" Riga",both+QStringList{QStringLiteral("email: ")+word});
  // Notes, prices, versions and prompts, with real spaces or with narrow ones.
  for(const auto* word:{"lunch @ mail.example","lunch @ noon","lunch~@~noon","lunch~@~reception","3~@~4.50","3 @ 4.50","v2.1~@~18.2.0","mei~@~laptop:","2026-12-22~@~10.30","lunch=@~mail.example","lunch=@~noon~example","ask=@noor~info","ask=@noor~org","ask~@noor example","mei~@~laptop: example","mei~@~laptop:~$ org","lunch~@~noon example","v2.1~@~18.2.0 example","ask~@noor. example","lunch~@~noon, example","v2.1 @noor. org"})
   rows(list+word,both);
  // Websites, hosts and files, also at an address's own domain.
  for(const auto* word:{"mail.example","www.mail.example","docs.mail.example","mymail.example","gomail.example","208gomail.example","www.email.example","docs.email.example","shop-email.example","www.freemail.example","web01.epost.example.org","shop-mail.example","https://mail.example","openGarage.example","notes.example.json","invoice.pdf","budget.org","web01.post.example.org","corinQstone.example"})
   rows(list+word,both);
  // No column of addresses, or another column.
  rows("ada@mail.example some more plain words | noor~@~mail,example | noorQmail.example",{"email: ada@mail.example"});
  rows("some ada@mail.example words | some liv@post.example words | noorQmail.example",{"email: ada@mail.example","email: liv@post.example"});
 }
 void anAddressWithoutItsAtSign() {
  QFETCH(QString,page);QFETCH(QStringList,expected);
  auto candidates=words(page.replace('~'," ~ ").replace('='," = "));
  for(int i=1;i<candidates.size();++i){
   const auto mark=candidates.at(i).text;if(mark!=QLatin1String("~")&&mark!=QLatin1String("="))continue;
   const int line=candidates.at(i).line,shift=candidates.at(i-1).rect.right()+1+(mark==QLatin1String("~")?3:6)-candidates.at(i+1).rect.left();
   candidates.removeAt(i);
   for(auto k=i;k<candidates.size()&&candidates.at(k).line==line;++k)candidates[k].rect.translate(shift,0);
  }
  QCOMPARE(found(candidates,quickRedact::find(candidates,{"email"},{})),expected);
 }
 // An underscore read as a space leaves the name's first part at the column's edge.
 void anAddressCutInAColumn() {
  auto page=words("ada@mail.example Cork | liv@mail.example Porto | petra kestrel@mailexauple Riga | petra kestrel@mailexauple Riga");
  // The first cut is as wide as an underscore, the second a real space's width and more.
  for(auto& word:page)if(word.line==3&&word.text!="petra")word.rect.translate(30,0);
  QCOMPARE(found(page,quickRedact::find(page,{"email"},{})),(QStringList{"email: ada@mail.example","email: liv@mail.example","email: kestrel@mailexauple"}));
  // One address at each of the two edges is no column.
  page=words("ada@mail.example Cork | petra kestrel@mailexauple Riga | Porto liv@mail.example");
  const auto edge=page.at(3).rect.left();
  for(auto& word:page)if(word.text.startsWith("liv"))word.rect.moveLeft(edge);
  QCOMPARE(found(page,quickRedact::find(page,{"email"},{})),(QStringList{"email: ada@mail.example","email: liv@mail.example"}));
 }
 // A pattern that backtracks for minutes stops within the budget, is named as
 // skipped, and the other patterns' marks are kept.
 void runawayPatternIsSkipped() {
  const auto page="JIRA-7 "+QString(5000,'a')+"b TICKET9 | "+QString(40,'a')+"b";
  const auto candidates=words(page);
  quickRedact::Result result;
  const auto ms=cpuMs([&]{result=quickRedact::find(candidates,{"list"},patterns({R"(\bJIRA-\d+\b)","(a+)+$",R"(\bTICKET\d+\b)"}),2000);});
  QVERIFY2(ms<2000,qPrintable(QString::number(ms)));
  QCOMPARE(found(candidates,result),(QStringList{"list: JIRA-7","list: TICKET9"}));
  QCOMPARE(result.skippedPatterns,QList<int>{1});
 }
 // Round 3 (M12, M13, M14): no windows. Each line is a subject, so a ticket
 // anywhere on a long line is found, a lookbehind sees the real line, and
 // repeated groups pair from the line's start.
 void eachLineIsOneSubject() {
  const auto filler=[](int n){return QString(n,'w');};
  // Where round 2's 1000-character windows cut.
  const auto lost=words(filler(245)+" "+filler(245)+" "+filler(245)+" "+filler(242)+" JIRA-7");
  QCOMPARE(found(lost,quickRedact::find(lost,{"list"},patterns({R"(\bJIRA-\d+)"}))),QStringList{"list: JIRA-7"});
  QStringList tagged;for(int i=0;i<300;++i)tagged.append(QStringLiteral("tag"));tagged.append("ID-4");
  const auto behind=words("tag ID-3 | "+tagged.join(' '));
  QCOMPARE(found(behind,quickRedact::find(behind,{"list"},patterns({R"((?<=^tag )ID-\d+)"}))),QStringList{"list: ID-3"});
  QStringList digits;for(int i=0;i<201;++i)digits.append(QStringLiteral("123456"));
  const auto pairs=words(digits.join(' '));
  const auto paired=quickRedact::find(pairs,{"list"},patterns({R"(\d{6} \d{6})"}));
  // 100 pairs from the start; the last number has no partner.
  QCOMPARE(paired.matches.size(),100);
  for(int i=0;i<100;++i)QCOMPARE(paired.matches.at(i).words,(QList<int>{2*i,2*i+1}));
 }
 // The lab recheck (31de163ea): an ordinary paragraph wrap carries no wrap
 // evidence, yet \s must reach the next line. Each pair of consecutive lines is
 // a subject joined with "\n"; a literal space does not match across a wrap
 // (QuickRedact.h says so), and nothing spans three lines.
 void patternsReachTheNextLine() {
  const auto wrap=words("Then we used quick | redact on the capture");
  QCOMPARE(found(wrap,quickRedact::find(wrap,{"list"},patterns({R"((?i)\bquick\sredact\b)"}))),QStringList{"list: quick redact"});
  QCOMPARE(found(wrap,quickRedact::find(wrap,{"list"},patterns({"quick redact"}))),QStringList{});
  const auto three=words("one ID- | 42 | and | ID- | x | 7");
  QCOMPARE(found(three,quickRedact::find(three,{"list"},patterns({R"(ID-\s\d+)",R"(ID-\s\w\s\d)"}))),QStringList{"list: ID- 42"});
  // A hit inside one line is claimed once, from the line: the pair adds none.
  const auto inside=words("JIRA-1 JIRA-2 | JIRA-3");
  const auto result=quickRedact::find(inside,{"list"},patterns({R"(JIRA-\d)"}));
  QCOMPARE(found(inside,result),(QStringList{"list: JIRA-1","list: JIRA-2","list: JIRA-3"}));
 }
 // Round 4 (M3): \C can match half of a character outside the BMP; the next
 // search starts on a whole one, so the pattern finishes and keeps its hits.
 void halfCharacterHitsKeepThePattern() {
  const auto candidates=words(QString::fromUtf8("\xF0\x9F\x98\x80x and JIRA-1"));
  const auto result=quickRedact::find(candidates,{"list"},patterns({R"(\C)"}));
  QCOMPARE(result.skippedPatterns,QList<int>{});
  QCOMPARE(found(candidates,result),(QStringList{QString::fromUtf8("list: \xF0\x9F\x98\x80x"),"list: and","list: JIRA-1"}));
 }
 // Round 4 (S3): a pair's hits that do not cross its break are left out where
 // they are found, so they never count toward a cap.
 void pairHitsOutsideTheBreakAreLeftOut() {
  QList<quickRedact::PatternOutcome> out;
  quickRedact::matchPatterns({"ab","cd","ab\ncd"},{R"(\S)",R"(b\nc)"},[&](quickRedact::PatternOutcome outcome){out.append(outcome);},{{},{},{2}});
  QCOMPARE(out.size(),2);
  QCOMPARE(out.at(0).hits,(QList<quickRedact::PatternHit>{{0,0,1},{0,1,1},{1,0,1},{1,1,1}}));
  QCOMPARE(out.at(1).hits,(QList<quickRedact::PatternHit>{{2,1,3}}));
 }
 // Round 5 (M3): \K after \C leaves an empty match inside a surrogate pair;
 // the retry starts on a whole character, so the pattern finishes and its
 // ticket lands.
 void emptyMatchInsideAPairStillFinishes() {
  const auto candidates=words(QStringLiteral("😀 JIRA-1"));
  const auto result=quickRedact::find(candidates,{"list"},patterns({QStringLiteral("JIRA-\\d|(?=😀)\\C\\K")}));
  QCOMPARE(result.skippedPatterns,QList<int>{});
  QCOMPARE(found(candidates,result),QStringList{"list: JIRA-1"});
 }
 // Round 5 (R1): an empty retry (\K after a letter) is never reported as a
 // hit; the search moves on and finds the ticket.
 void anEmptyRetryIsNeverAHit() {
  QList<quickRedact::PatternOutcome> out;
  quickRedact::matchPatterns({"a JIRA-1"},{R"((?=a)|a\K|JIRA-\d)"},[&](quickRedact::PatternOutcome outcome){out.append(outcome);});
  QCOMPARE(out.size(),1);QVERIFY(out.first().finished);
  QCOMPARE(out.first().hits,(QList<quickRedact::PatternHit>{{0,2,6}}));
 }
 // Round 5: ordinary patterns on text full of emoji and joined emoji
 // sequences, on one line and across a wrap. Every hit lands, and every range
 // starts and ends on a whole character at a word edge.
 void ordinaryPatternsAmongEmoji() {
  const QString family=QStringLiteral("👨‍👩‍👧"),flag=QStringLiteral("🏳️‍🌈");
  const QString first=family+" JIRA-12 🎉JIRA-3 😀 quick",second="redact "+flag+" JIRA-77👍 x";
  const QStringList list{R"(\bJIRA-\d+\b)",R"((?i)\bquick\sredact\b)"};
  const auto candidates=words(first+" | "+second);
  const auto result=quickRedact::find(candidates,{"list"},patterns(list));
  QCOMPARE(result.skippedPatterns,QList<int>{});
  QCOMPARE(found(candidates,result),(QStringList{"list: JIRA-12",QStringLiteral("list: 🎉JIRA-3"),"list: quick redact",QStringLiteral("list: JIRA-77👍")}));
  // The ranges themselves, over the subjects find sends: the two lines and their pair.
  const QStringList subjects{first,second,first+"\n"+second};
  QList<quickRedact::PatternOutcome> out;
  quickRedact::matchPatterns(subjects,list,[&](quickRedact::PatternOutcome outcome){out.append(outcome);},{{},{},{first.size()}});
  QStringList texts;
  for(const auto& outcome:out){
   QVERIFY(outcome.finished);
   for(const auto& hit:outcome.hits){
    const auto& text=subjects.at(hit.subject);const auto end=hit.start+hit.length;
    QVERIFY(!text.at(hit.start).isLowSurrogate());QVERIFY(end==text.size()||!text.at(end).isLowSurrogate());
    texts.append(text.mid(hit.start,hit.length));
   }
  }
  QCOMPARE(texts,(QStringList{"JIRA-12","JIRA-3","JIRA-77","quick\nredact"}));
 }
 // CodeRabbit 4612083918: a match across two visual rows makes two marks, one
 // per row, even when recognition gave both rows one line id; each mark comes
 // with its own words' box. One row with two line ids is one mark.
 void marksFollowVisualRows() {
  const QList<RecognizedWord> two{{"ALPHA-",QRect(0,0,48,20),90,0},{"BETA",QRect(200,40,32,20),90,0}};
  const auto boxes=quickRedact::markBoxes(two,{"list",{0,1}},QRect(0,0,400,200));
  QCOMPARE(boxes.size(),2);
  QCOMPARE(boxes.at(0).words,QRect(0,0,48,20));QCOMPARE(boxes.at(1).words,QRect(200,40,32,20));
  QVERIFY(!boxes.at(0).mark.intersects(boxes.at(1).mark));
  const QList<RecognizedWord> one{{"split",QRect(0,0,40,20),90,0},{"line",QRect(48,1,32,20),90,1}};
  const auto row=quickRedact::markBoxes(one,{"list",{0,1}},QRect(0,0,400,200));
  QCOMPARE(row.size(),1);QCOMPARE(row.first().words,QRect(0,0,80,21));
  QCOMPARE(quickRedact::marks(two,{"list",{0,1}},QRect(0,0,400,200)).size(),2);
 }
 // #1838: the side margin is one and a half of the edge word's own glyphs, not of
 // the row's span with its gaps counted as characters, and it stops short of an
 // unmatched word on the row. The geometry is #1806's capture: before, the cover
 // reached 10 px into "Card".
 void marksLeaveNeighboursReadable() {
  const QList<RecognizedWord> row{{"Card",QRect(24,100,88,30),90,0},{"4111",QRect(140,100,88,30),90,0},{"1111",QRect(250,100,88,30),90,0},
                                  {"1111",QRect(360,100,88,30),90,0},{"1111",QRect(470,100,88,30),90,0},{"exp",QRect(600,100,66,30),90,0}};
  const QRect digits(140,100,418,30);
  const auto boxes=quickRedact::markBoxes(row,{"card",{1,2,3,4}},QRect(0,0,800,300));
  QCOMPARE(boxes.size(),1);QCOMPARE(boxes.first().words,digits);
  const auto mark=boxes.first().mark;
  QVERIFY2(mark.left()>row.at(0).rect.right()+1,qPrintable(QString::number(mark.left())));
  QVERIFY2(mark.right()<row.at(5).rect.left()-1,qPrintable(QString::number(mark.right())));
  QVERIFY(mark.contains(digits));
  // With room, the margin is still a glyph and a half (22 px glyphs) on each side.
  const QList<RecognizedWord> alone{row.at(1),row.at(2),row.at(3),row.at(4)};
  const auto free=quickRedact::markBoxes(alone,{"card",{0,1,2,3}},QRect(0,0,800,300)).first().mark;
  QCOMPARE(free.left(),digits.left()-33);QCOMPARE(free.right(),digits.right()+33);
  // A neighbour touching the match never shrinks the cover below the matched box,
  // and a word on another row does not limit it.
  const QList<RecognizedWord> tight{{"x",QRect(130,100,9,30),90,0},row.at(1),{"y",QRect(229,100,9,30),90,0},{"below",QRect(0,160,800,30),90,1}};
  const auto close=quickRedact::markBoxes(tight,{"card",{1}},QRect(0,0,800,300)).first().mark;
  QCOMPARE(close.left(),140);QCOMPARE(close.right(),227);QVERIFY(close.top()<100&&close.bottom()>129);
 }
 // #1838, measured on Liberation Sans at 13 px: the last "1111" box ends 4 px
 // before its ink and the box of "is" begins 6 px before its own, so a cover
 // that stops at the neighbour's box leaves a sliver of the digit. With the
 // picture, the cover runs across the space and stops before the "i". The
 // background is noisy and the glyphs are solid, so the ink is the commonest
 // exact colour: the paper must still be found.
 void marksCrossTheSpaceInThePicture() {
  QImage picture(200,120,QImage::Format_RGB32);
  quint32 seed=1838;
  for(int y=0;y<picture.height();++y)for(int x=0;x<picture.width();++x){seed=seed*1664525u+1013904223u;const int d=int((seed>>24)%13)-6;picture.setPixel(x,y,qRgb(236+d,236+d,236+d));}
  const auto bars=[&](QImage& image,std::initializer_list<QPair<int,int>> columns){for(const auto& [from,to]:columns)for(int x=from;x<=to;++x)for(int y=81;y<=89;++y)image.setPixel(x,y,qRgb(40,40,40));};
  bars(picture,{{96,98},{103,105},{110,112},{117,120},{126,127},{129,133}});
  const QList<RecognizedWord> row{{"1111",QRect(94,79,23,17),90,0},{"is",QRect(120,79,12,17),90,0}};
  const auto mark=quickRedact::markBoxes(row,{"card",{0}},picture.rect(),picture).first().mark;
  QVERIFY2(mark.right()>=120&&mark.right()<126,qPrintable(QString::number(mark.right())));
  QVERIFY(mark.left()<=96);
  // No blank column between the words (a textured background): the whole
  // margin, a glyph and a half, stays.
  QImage checks(200,120,QImage::Format_RGB32);
  for(int y=0;y<checks.height();++y)for(int x=0;x<checks.width();++x)checks.setPixel(x,y,(x+y)%2?qRgb(255,255,255):qRgb(0,0,0));
  QCOMPARE(quickRedact::markBoxes(row,{"card",{0}},checks.rect(),checks).first().mark.right(),116+9);
 }
 // Sol review of #1842: the cover never stops at a gap inside the match, and
 // a neighbour's box is trusted only where the picture agrees with it.
 void marksNeverStopInsideTheMatch() {
  const auto page=[](QImage::Format format,QRgb paper){QImage image(200,60,format);image.fill(paper);return image;};
  const auto ink=[](QImage& image,int x0,int x1,int y0,int y1){for(int x=x0;x<=x1;++x)for(int y=y0;y<=y1;++y)image.setPixel(x,y,qRgba(0,0,0,255));};
  const auto right=[](const QList<RecognizedWord>& row,const QImage& image){return quickRedact::markBoxes(row,{"list",{0}},image.rect(),image).first().mark.right();};
  // "abcd" with its box ending at 99 (10 px glyphs, a 15 px margin); its last
  // glyph's ink is at 103-105 after a 3 px gap; the neighbour's ink starts at 107.
  QImage wide=page(QImage::Format_RGB32,qRgb(255,255,255));
  ink(wide,62,99,12,27);ink(wide,103,105,12,27);ink(wide,107,120,12,27);
  // S1: the neighbour's box where its ink starts, then 6 px early, in the gap
  // inside the match: both times the glyph at 103-105 is covered and 107 is not.
  QCOMPARE(right({{"abcd",QRect(60,10,40,20),90,0},{"next",QRect(107,10,20,20),90,0}},wide),105);
  QCOMPARE(right({{"abcd",QRect(60,10,40,20),90,0},{"next",QRect(101,10,20,20),90,0}},wide),105);
  // Round 3: a narrow last glyph (102-103) within a pixel of the neighbour's
  // box edge (103), after a narrower blank than the space behind it (104-108),
  // is the match's; the neighbour's ink at 109 stays.
  QImage narrow=page(QImage::Format_RGB32,qRgb(255,255,255));
  ink(narrow,62,99,12,27);ink(narrow,102,103,12,27);ink(narrow,109,120,12,27);
  QCOMPARE(right({{"abcd",QRect(60,10,40,20),90,0},{"next",QRect(103,10,20,20),90,0}},narrow),107);
  // S8: a picture cut off just past the neighbour's first ink still shows the space.
  QCOMPARE(right({{"abcd",QRect(60,10,40,20),90,0},{"next",QRect(107,10,20,20),90,0}},wide.copy(0,0,115,60)),105);
  // S6: a box that agrees with the picture is not crossed for an equally near
  // gap after the neighbour's first stroke (space 102-103, stroke 104, gap 105).
  QImage stroke=page(QImage::Format_RGB32,qRgb(255,255,255));
  ink(stroke,62,101,12,27);ink(stroke,104,104,12,27);ink(stroke,106,120,12,27);
  QCOMPARE(right({{"abcd",QRect(60,10,40,20),90,0},{"next",QRect(104,10,20,20),90,0}},stroke),102);
  // S2: matched ink below the neighbour's rows runs to 106, right up to the
  // neighbour's box; no blank column is left, so the whole margin stays.
  QImage low=page(QImage::Format_RGB32,qRgb(255,255,255));
  ink(low,62,99,12,17);ink(low,100,106,22,27);ink(low,107,126,10,17);
  QVERIFY(right({{"abcd",QRect(60,10,40,20),90,0},{"up",QRect(107,10,20,8),90,0}},low)>=106);
  // S5: ink filling most of the mark's rows is not taken for paper.
  QImage heavy=page(QImage::Format_RGB32,qRgb(255,255,255));
  ink(heavy,62,99,10,29);ink(heavy,99,101,5,34);ink(heavy,102,102,8,31);ink(heavy,104,114,8,31);
  QVERIFY(right({{"abcd",QRect(60,10,40,20),90,0},{"next",QRect(104,10,11,20),90,0}},heavy)>=102);
  // S3: opaque ink on a half-transparent white picture: what shows between the
  // words depends on the viewer, so the whole margin stays.
  QImage clear=page(QImage::Format_ARGB32,qRgba(255,255,255,128));
  ink(clear,62,99,12,27);ink(clear,107,120,12,27);
  QCOMPARE(right({{"abcd",QRect(60,10,40,20),90,0},{"next",QRect(107,10,20,20),90,0}},clear),99+15);
 }
 // #1846: one match whose words sit in two columns of a row (two windows side by side, as k72's
 // capture showed) gets a mark per column, so no mark spans the space between them; words a word
 // space apart keep one mark.
 void marksSplitAtColumns() {
  const QList<RecognizedWord> row{{"4111",QRect(0,0,32,20),90,0},{"1111",QRect(40,0,32,20),90,0},{"1111",QRect(80,0,32,20),90,0},{"1111",QRect(120,0,32,20),90,0},
   {"MC",QRect(700,0,16,20),90,0},{"5555",QRect(724,0,32,20),90,0},{"5555",QRect(764,0,32,20),90,0},{"5555",QRect(804,0,32,20),90,0},{"4444",QRect(844,0,32,20),90,0}};
  const auto boxes=quickRedact::markBoxes(row,{"key",{0,1,2,3,5,6,7,8}},QRect(0,0,1000,100));
  QCOMPARE(boxes.size(),2);
  QCOMPARE(boxes.at(0).words,QRect(0,0,152,20));QCOMPARE(boxes.at(1).words,QRect(724,0,152,20));
  // Neither mark spans the gap between the columns; a mark's inner margin may reach a word beside it.
  for(const auto& box:boxes)QVERIFY(!box.mark.intersects(QRect(200,0,480,20)));
  const auto together=quickRedact::markBoxes(row,{"key",{0,1,2,3}},QRect(0,0,1000,100));
  QCOMPARE(together.size(),1);
 }
 // #2825: Tesseract can skip some of a key's characters. The hole is covered with the key when the picture shows text
 // across it, and stays readable when it is blank, too wide or holds a word of its own.
 void marksCoverAHoleInsideAKey() {
  const auto marks=[](const QList<QPair<int,int>>& ink,int second,const QList<RecognizedWord>& more={}){
   QImage image(1000,60,QImage::Format_RGB32);image.fill(Qt::white);
   {QPainter p(&image);for(const auto& [from,to]:ink)for(int x=from;x<to;x+=8)p.fillRect(QRect(x,22,6,16),Qt::black);}
   QList<RecognizedWord> row{{"vSWQ9iE8TxIu",QRect(0,20,96,20),90,0},{"GexnNwVvWWYK",QRect(second,20,96,20),90,0}};row+=more;
   return quickRedact::markBoxes(row,{"key",{0,1}},image.rect(),image).size();
  };
  QCOMPARE(marks({{0,272}},176),1);
  QCOMPARE(marks({{0,96},{176,272}},176),2);
  QCOMPARE(marks({{0,496}},400),2);
  // #3329: ten line heights are the taller word's, since Tesseract's boxes on one line differ in height.
  {QImage image(1000,60,QImage::Format_RGB32);image.fill(Qt::white);
   {QPainter p(&image);for(int x=0;x<300;x+=6)p.fillRect(QRect(x,24,5,9),Qt::black);}
   const QList<RecognizedWord> row{{"ciOiIUzlINilsInR5cCl6lkpX",QRect(0,24,64,9),15,0},{"VCJ9.",QRect(200,20,96,16),80,0}};
   QCOMPARE(quickRedact::markBoxes(row,{"key",{0,1}},image.rect(),image).size(),1);}
  QCOMPARE(marks({{0,272}},176,{{"note",QRect(120,20,32,20),90,0}}),2);
 }
 // #2825: the pieces of one key, in boxes as Tesseract gave them.
 void keysKeepTheirPiecesTogether() {
  const auto at=[](const QString& text,int x,int width){return RecognizedWord{text,QRect(x,20,width,20),90,0};};
  // The first box runs on under the next two pieces, and the last piece stands where it ends.
  const QString jwt=QString("ey")+"JhbGciOiJIUzI1NiIsInR5cCI6IkpXVCJ9.";
  const QList<RecognizedWord> wide{at(jwt,0,700),at("eyJzdWIiOiIxMjM0",300,130),at("NTY3ODkwIn0",440,90),at(".dozjgNryP4J3jVmNHl0w5N",704,190)};
  QCOMPARE(found(wide,{"key"}),QStringList{"key: "+jwt+" eyJzdWIiOiIxMjM0 NTY3ODkwIn0 .dozjgNryP4J3jVmNHl0w5N"});
  // Characters missing from the middle of a token whose beginning gives its length.
  const auto head=QString("gh")+"p_aB3dE5fG7hJ9kL1";
  const QList<RecognizedWord> cut{at(head,0,144),at("tU9vW1xY3z5AmN3pQ",240,136)};
  QCOMPARE(found(cut,{"key"}),QStringList{"key: "+head+" tU9vW1xY3z5AmN3pQ"});
  for(const auto& before:{QString("GITHUB_TOKEN="),QString("\"")}){
   const int width=int(before.size()+head.size())*8;
   QCOMPARE(found({at(before+head,0,width),at("tU9vW1xY3z5AmN3pQ",width+96,136)},{"key"}),QStringList{"key: "+before+head+" tU9vW1xY3z5AmN3pQ"});
  }
  // A token that ended before its kind's length reaches nothing further along the row.
  const auto ended=QString("github")+"_pat_11ABCDEF1234567890abcdEF,";
  QCOMPARE(found({at(ended,0,300),at("x7Kq2Rt9",500,80)},{"key"}),QStringList{"key: "+ended});
  QCOMPARE(found({at(head,0,144),at("Expires",240,56),at("tomorrow",304,64)},{"key"}),QStringList{});
 }
 // #2825: what Tesseract makes of small type, known by the word's own confidence or width.
 void smallTypeMisreadWords() {
  const auto read=[](const QString& text,int confidence,const QStringList& kinds,int width=160){return found({{text,QRect(0,20,width,12),confidence,0}},kinds);};
  // An address whose "@" was read as a letter or sign that looks like it.
  for(const auto* address:{"corpusGexample.invalid","j.doeQmail.example.co.uk","leilaWgmail.com","anna\u00aeproton.me","annaGproton.me","<lucas-costaWoutlook.com>","tomas_ito\u00aeharbor.example,"})
   QCOMPARE(read(QString::fromUtf8(address),45,{"email"}),QStringList{"email: "+QString::fromUtf8(address)});
  // Read clearly, or before another domain, as a name in mixed case has it, it stays as read.
  for(const auto* name:{"myQuery.net","noteGate.com","docs.openGraph.org","www.movieWorks.com","my-noteGate.com"})QCOMPARE(read(name,45,{"email"}),QStringList{});
  QCOMPARE(read("corpusGexample.invalid",95,{"email"}),QStringList{});
  // A card number with the border between two long runs of a digit moved by one.
  QCOMPARE(read("9999999000000006",55,{"card"}),QStringList{"card: 9999999000000006"});
  QCOMPARE(read("9999999000000006",92,{"card"}),QStringList{});
  QCOMPARE(read("4417123456789114",55,{"card"}),QStringList{});
  // A key ID read with too few characters is as wide as a whole one.
  const auto brief=QString("AK")+"IAAADAA",moved=QString("AK")+"ITAAAAAAAAAAAAABAAA";
  QCOMPARE(read(brief,0,{"key"},144),QStringList{"key: "+brief});
  QCOMPARE(read(brief,0,{"key"},90),QStringList{});
  for(const auto* body:{"XXXXX","00000","O0O0","XXXXXXXX","00000000","XXXXXXXXXXXXXXX"})QCOMPARE(read(QString("AK")+"IA"+body,0,{"key"},180),QStringList{});
  QCOMPARE(read(moved,10,{"key"}),QStringList{"key: "+moved});
  for(const auto* name:{"AKITAKATAGAWARIVERSIDE","AKITAKATAGAWARVERSIDE"})QCOMPARE(read(name,60,{"key"},180),QStringList{});
 }
 // #3329: the pieces of a web token as Tesseract gives them in small type.
 void webTokenPiecesAsMisread() {
  const auto at=[](const QString& text,int x,int width,int height=15){return RecognizedWord{text,QRect(x,20,width,height),30,0};};
  const auto texts=[](const QList<RecognizedWord>& row){QStringList words;for(const auto& word:row)words.append(word.text);return QStringList{"key: "+words.join(' ')};};
  const auto head=QString("ey")+"JhbGciOiJub251",second=QString("ey")+"JzdWliOiJzeW50aG";
  // A box far too narrow for its letters: the next piece stands where they end, not a column away.
  const QList<RecognizedWord> narrow{at(head,12,113),at("In0."+second,126,73),at("VOaWMtaW52Y",292,94,12),at("WxpZCJ9.",393,61),at("bm90LWEtc2InbmF0dXJI",454,157)};
  QCOMPARE(found(narrow,{"key"}),texts(narrow));
  // More misread characters than a word may have elsewhere.
  const QList<RecognizedWord> noisy{at(QString("ey")+"JhbGciOiJSUzl1NilsInRScCl",36,200),at("\u00e9lkpXVC)9.ey|zdW1i0i]",238,140),at("4QWN",380,30),at("In\u00ae@.",412,34),at("A8GI8vWwHtC391t2syo",448,150)};
  QCOMPARE(found(noisy,{"key"}),texts(noisy));
  // PaddleOCR reads a zero with a stroke as a theta, a character no token has.
  const auto theta=QString("ey")+"JhbGci0iJub25lIn\u03b8.ey"+"JzdwIi0iJzew50aGV\u03b8awMtZHlscWF0In\u03b8.SQuSTJSqGPNAHyljolFcCH";
  QCOMPARE(found({at(theta,14,610)},{"key"}),QStringList{"key: "+theta});
  const auto braced="{"+QString(theta).replace("ci0i","ciOi");QCOMPARE(found({at(braced,14,618)},{"key"}),QStringList{"key: "+braced});
  // Neon on #3468: also after words that hold an "eyl" or "ey" of their own, and past an equals sign.
  for(const auto& before:{QStringList{"they","logged","in."},QStringList{"they","left","the","staging","request","for","header="}}){
   QList<RecognizedWord> row;int x=14;for(const auto& word:before){row.append(at(word,x,int(word.size())*8));x+=int(word.size())*8+8;}
   row.append(at(theta,x,610));const auto read=found(row,{"key"});
   QVERIFY2(read.size()==1&&read.first().endsWith(theta),qPrintable(read.join('/')));
  }
  // A caret read into the start, before a hole in the second part; and a piece with misread characters after a narrow box.
  const QList<RecognizedWord> caret{at("l"+head+"In0."+second,12,260),at("VOaWMtaW52Y",340,94)},after{at(head,12,113),at("In0."+second,126,73),at("In\u00ae@Kx7]",292,60)};
  for(const auto& row:{caret,after})QCOMPARE(found(row,{"key"}),texts(row));
  // What stands a column away from the token stays readable, and so do words in brackets beside it.
  auto beside=narrow;beside.append(at("[copy]",620,45));beside.append(at("Rotated",760,55));
  QCOMPARE(found(beside,{"key"}),texts(narrow));
  // A word that only begins like a token doesn't draw anything in.
  QCOMPARE(found({at("eyJafjallajokull",12,113),at("(2010]",126,40),at("Kx7@Qp9]",300,60)},{"key"}),QStringList{});
 }
 // #2825: a web token goes on past a hole as wide as five lines are tall, to a piece that is no word.
 void webTokenRunsOnOverAHole() {
  const auto at=[](const QString& text,int x,int width){return RecognizedWord{text,QRect(x,20,width,20),40,0};};
  const auto head=QString("ey")+"JhbGciOiJub251In0.eyJzdWliOiJzeW";
  QCOMPARE(found({at(head,0,240),at("WxpZCJ9.bm90LWEtc2InbmF0dXJI",330,220)},{"key"}),QStringList{"key: "+head+" WxpZCJ9.bm90LWEtc2InbmF0dXJI"});
  QCOMPARE(found({at(head,0,240),at("WxpZCJ9.bm90LWEtc2InbmF0dXJI",345,220)},{"key"}).first(),"key: "+head);
  QCOMPARE(found({at(head,0,240),at("documentation",330,110)},{"key"}),QStringList{"key: "+head});
 }
 // Sol on #1846: a side split off from its row keeps the whole margin, since a box can stop short
 // of its last glyph (ink at x 103-105 past a box ending at 99, a neighbour box from 103 whose ink
 // starts at 109), and every run keeps the padded height of the whole visual row.
 void splitMarksKeepTheirMargins() {
  QImage image(1000,100,QImage::Format_RGB32);image.fill(Qt::white);
  {QPainter p(&image);p.fillRect(QRect(0,22,100,16),Qt::black);p.fillRect(QRect(103,22,3,16),Qt::black);p.fillRect(QRect(109,22,12,16),Qt::black);p.fillRect(QRect(600,22,60,16),Qt::black);}
  const QList<RecognizedWord> row{{"4111",QRect(0,20,100,20),90,0},{"MC",QRect(103,20,18,20),90,0},{"5555",QRect(600,20,60,20),90,0}};
  const auto boxes=quickRedact::markBoxes(row,{"key",{0,2}},QRect(0,0,1000,100),image);
  QCOMPARE(boxes.size(),2);
  QVERIFY(boxes.at(0).mark.right()>=105);
  const QList<RecognizedWord> stepped{{"4111",QRect(0,20,40,20),90,0},{"5555",QRect(600,30,40,20),90,0}};
  const auto tall=quickRedact::markBoxes(stepped,{"key",{0,1}},QRect(0,0,1000,100));
  QCOMPARE(tall.size(),2);
  for(const auto& box:tall){QVERIFY(box.mark.top()<=13);QVERIFY(box.mark.bottom()>=57);}
  // The outer edge's neighbour scan covers the row's height too (Sol's geometry): a stroke at
  // y 46-47 below a short run is matched ink, not blank paper.
  QImage high(200,80,QImage::Format_RGB32);high.fill(Qt::white);
  {QPainter p(&high);p.fillRect(QRect(QPoint(10,24),QPoint(19,45)),Qt::black);p.fillRect(QRect(QPoint(98,30),QPoint(109,39)),Qt::black);
   p.fillRect(QRect(QPoint(116,30),QPoint(124,39)),Qt::black);p.fillRect(QRect(QPoint(113,46),QPoint(115,47)),Qt::black);}
  const QList<RecognizedWord> edge{{"41",QRect(QPoint(10,24),QPoint(19,45)),90,0},{"555",QRect(QPoint(98,30),QPoint(109,39)),90,0},{"ok",QRect(QPoint(116,30),QPoint(124,39)),90,0}};
  const auto split=quickRedact::markBoxes(edge,{"key",{0,1}},QRect(0,0,200,80),high);
  QCOMPARE(split.size(),2);
  QVERIFY(split.at(1).mark.right()>=115);
 }
 // #2988: small type can be read with a space for an underscore. The ink between the words decides.
 void anUnderscoreReadAsASpace_data() {
  QTest::addColumn<QString>("ink");QTest::addColumn<bool>("dark");QTest::addColumn<bool>("covered");
  for(const bool dark:{false,true})for(const auto& [ink,covered]:{std::pair{"underscore",true},{"underscore above a spelling line",true},{"underscore in a link after a picture",true},{"underscore between tails",true},{"nothing",false},{"spelling line",false},{"link's underline",false},
   {"underline broken at a tail",false},{"border",false},{"letters' feet",false},{"stroke below a letter",false},{"red stroke",false},{"hyphen",false},{"dashed border",false},{"next line",false}})
   QTest::newRow(qPrintable(QString(ink)+(dark?" on dark":"")))<<QString(ink)<<dark<<covered;
 }
 void anUnderscoreReadAsASpace() {
  QFETCH(QString,ink);QFETCH(bool,dark);QFETCH(bool,covered);
  QImage image(320,90,QImage::Format_RGB32);image.fill(dark?qRgb(30,30,34):qRgb(255,255,255));
  const auto text=ink=="underscore in a link after a picture"?(dark?QColor(88,166,255):QColor(26,115,232)):dark?QColor(222,222,222):QColor(30,30,30),red=QColor(230,40,40);
  QPainter p(&image);
  // Letters of six pixels, two strokes each, whose feet stand on row 45.
  for(const auto& [from,to]:{std::pair{20,59},{72,240}})for(int x=from;x+5<=to;x+=8){p.fillRect(x,36,2,10,text);p.fillRect(x+4,36,2,10,text);p.fillRect(x,44,6,2,text);}
  // An editor's dotted line, also through the gap.
  if(ink.contains("spelling"))for(int x=20;x<240;x+=4)p.fillRect(x,49,1,2,red);
  if(ink.startsWith("underscore"))p.fillRect(61,47,9,1,text);
  if(ink=="underscore between tails")for(const int x:{30,46,76,92,108})p.fillRect(x,46,5,3,text);
  if(ink=="underscore in a link after a picture")p.fillRect(0,25,19,21,red);
  if(ink=="hyphen")p.fillRect(62,42,7,1,text);
  if(ink=="dashed border")for(int x=5;x<320;x+=14)p.fillRect(x,48,9,1,text);
  // The next line's "T", under the gap.
  if(ink=="next line"){p.fillRect(62,51,8,1,text);p.fillRect(65,51,2,10,text);}
  if(ink=="link's underline")p.fillRect(20,47,221,1,text);
  if(ink=="underline broken at a tail"){p.fillRect(20,47,36,1,text);p.fillRect(61,47,9,1,text);p.fillRect(74,47,166,1,text);}
  if(ink=="border")p.fillRect(0,48,320,1,text);
  if(ink=="letters' feet")p.fillRect(61,45,9,1,text);
  if(ink=="stroke below a letter"){p.fillRect(63,38,5,6,text);p.fillRect(61,47,9,1,text);}
  if(ink=="red stroke")p.fillRect(61,47,9,1,red);
  p.end();
  const QList<RecognizedWord> row{{"ansel",QRect(20,30,40,20),90,0},{"thistledown@mail.example",QRect(72,30,169,20),90,0}};
  const auto left=quickRedact::markBoxes(row,{"email",{1}},image.rect(),image).first().mark.left();
  QCOMPARE(left<=20,covered);
  // Words that a picture's top edge cuts off have no feet to look below.
  auto cut=row;for(auto& word:cut)word.rect.translate(0,-48);
  QVERIFY(!quickRedact::markBoxes(cut,{"email",{1}},image.rect(),image).isEmpty());
  // Boxes that end at the letters' feet, and the next line's "T" as low as a stroke may stand.
  if(ink=="nothing"){
   auto tight=row;for(auto& word:tight)word.rect.setHeight(16);
   for(const int y:{49,48}){auto next=image;{QPainter t(&next);t.fillRect(62,y,8,2,text);t.fillRect(65,y,2,10,text);}
    QVERIFY(quickRedact::markBoxes(tight,{"email",{1}},next.rect(),next).first().mark.left()>55);}
  }
  // The same words on a bar that ends right below them, on a page in the text's color.
  if(ink=="underscore"){
   auto tight=row;for(auto& word:tight)word.rect.setHeight(16);
   for(const int end:{48,49,50}){auto bar=image;{QPainter t(&bar);t.fillRect(0,end,320,42,text);for(const int x:{20,72})t.fillRect(x,36,38,2,text);}
    QVERIFY(quickRedact::markBoxes(tight,{"email",{1}},bar.rect(),bar).first().mark.left()<=20);}
  }
  // Only an address holds one, and only a word that can be its first part joins.
  QVERIFY(quickRedact::markBoxes(row,{"key",{1}},image.rect(),image).first().mark.left()>55);
  auto label=row;label.first().text="email:";
  QVERIFY(quickRedact::markBoxes(label,{"email",{1}},image.rect(),image).first().mark.left()>55);
 }
 void anUnderscoreAtTheSplit() {
  const QList<RecognizedWord> row{{"to",QRect(0,0,16,20),90,0},{"agnes",QRect(24,0,40,20),90,0},{"_moreau@harborpost.example",QRect(67,0,208,20),90,0}};
  QCOMPARE(found(row,QStringList{"email"}),QStringList{"email: agnes _moreau@harborpost.example"});
  const QList<RecognizedWord> ends{{"agnes_",QRect(24,0,48,20),90,0},{"moreau@harborpost.example",QRect(75,0,200,20),90,0}};
  QCOMPARE(found(ends,QStringList{"email"}),QStringList{"email: agnes_ moreau@harborpost.example"});
  // A word space away it is a word of its own.
  auto apart=row;apart.last().rect.translate(5,0);
  QVERIFY(!found(apart,QStringList{"email"}).join(' ').contains("agnes"));
  // A blank to fill in before an address.
  const QList<RecognizedWord> form{{"Email",QRect(0,0,40,20),90,0},{"___",QRect(43,0,24,20),90,0},{"agnes@harborpost.example",QRect(70,0,192,20),90,0}};
  QCOMPARE(found(form,QStringList{"email"}),QStringList{"email: agnes@harborpost.example"});
 }
 // #1854, as putgd-ocr read "write to jane.doe@example.com before" in Red Hat
 // Display at 10 px on a dark panel: the dot was dropped and "jane" and
 // "doe@example.com" came back 2 px apart, like every word space on the line.
 // The dot's ink lies between the boxes and no blank run there is wider than
 // a gap between the address's own glyphs, so "jane" is covered with the
 // match; "to" and "before" stay readable.
 void marksCoverAWordJoinedByADroppedDot() {
  QImage dark(260,80,QImage::Format_RGB32);dark.fill(qRgb(30,30,30));
  const auto ink=[&](int x0,int x1,int y0=50,int y1=59){for(int x=x0;x<=x1;++x)for(int y=y0;y<=y1;++y)dark.setPixel(x,y,qRgb(220,220,220));};
  ink(95,103);
  // The dot (125-126, its two bottom rows) touches the "e" and the "d" only at
  // their corners.
  ink(106,107);ink(109,112);ink(114,117);ink(119,124,50,57);
  ink(125,126,58,59);
  ink(127,131,50,57);for(int x=133;x<216;x+=6)ink(x,x+4);
  ink(219,245);
  const QList<RecognizedWord> row{{"to",QRect(95,50,9,10),90,0},{"jane",QRect(106,50,19,10),90,0},{"doe@example.com",QRect(127,50,89,10),90,0},{"before",QRect(219,50,27,10),90,0}};
  const auto boxes=quickRedact::markBoxes(row,{"email",{2}},dark.rect(),dark);
  QCOMPARE(boxes.size(),1);
  const auto mark=boxes.first().mark;
  QVERIFY2(mark.left()<=106&&mark.left()>103,qPrintable(QString::number(mark.left())));
  QVERIFY2(mark.right()>=215&&mark.right()<219,qPrintable(QString::number(mark.right())));
  // What a deleted suggestion is remembered by stays the matched word's box.
  QCOMPARE(boxes.first().words,row.at(2).rect);
  // Without the dot's ink the gap is a word space: "jane" stays readable.
  for(int y=58;y<=59;++y)for(int x=125;x<=126;++x)dark.setPixel(x,y,qRgb(30,30,30));
  QVERIFY(quickRedact::markBoxes(row,{"email",{2}},dark.rect(),dark).first().mark.left()>124);
  // The same line on a white panel, as this fix's desktop fixture drew it: the
  // dot's anti-aliased ink is about a third of the text's contrast.
  QImage light(260,80,QImage::Format_RGB32);light.fill(Qt::white);
  for(int y=0;y<light.height();++y)for(int x=0;x<light.width();++x)if(x!=125&&x!=126&&qRed(dark.pixel(x,y))>100)light.setPixel(x,y,qRgb(0,0,0));
  for(int y=58;y<=59;++y)for(int x=125;x<=126;++x)light.setPixel(x,y,qRgb(170,170,170));
  const auto leftOf=[&](const QImage& image){return quickRedact::markBoxes(row,{"email",{2}},image.rect(),image).first().mark.left();};
  QVERIFY2(leftOf(light)<=106,qPrintable(QString::number(leftOf(light))));
  // Sol round 2 on #1864: a solid dot whose faint corner pixel (125,57) touches
  // the "e" at a quarter of the contrast is still a dot at half.
  for(int y=58;y<=59;++y)for(int x=125;x<=126;++x)light.setPixel(x,y,qRgb(0,0,0));
  light.setPixel(125,57,qRgb(170,170,170));
  QVERIFY2(leftOf(light)<=106,qPrintable(QString::number(leftOf(light))));
  // Sol round 3 on #1864: an ordinary 1 px word space after "More", with a lone dark pixel of its
  // "e" (105) that a fainter one (104) ties back to the letter. That pixel is no dropped dot, so
  // "More" is not joined; the margin may still take its last letter, as reach() does on nightly.
  QImage more(260,80,QImage::Format_RGB32);more.fill(Qt::white);
  for(int x=80;x<=103;++x)for(int y=50;y<=59;++y)if(x%5!=4)more.setPixel(x,y,qRgb(0,0,0));
  more.setPixel(104,55,qRgb(180,180,180));more.setPixel(105,55,qRgb(100,100,100));
  for(int x=107;x<200;x+=6)for(int i=0;i<5;++i)for(int y=50;y<=59;++y)more.setPixel(x+i,y,qRgb(0,0,0));
  const QList<RecognizedWord> plain{{"More",QRect(80,50,24,10),90,0},{"jane@example.com",QRect(107,50,96,10),90,0}};
  const auto kept=quickRedact::markBoxes(plain,{"email",{1}},more.rect(),more).first().mark.left();
  QVERIFY2(kept>90,qPrintable(QString::number(kept)));
  // Without the picture nothing is joined.
  QVERIFY(quickRedact::markBoxes(row,{"email",{2}},light.rect()).first().mark.left()>124);
 }
 // CodeRabbit 4613753565: the first initial is a whole character, even outside the BMP.
 void anInitialOutsideTheBmp() {
  const auto candidates=words(QStringLiteral("\U00010400Stone wrote"));
  QCOMPARE(found(candidates,quickRedact::find(candidates,{"name"},account("zz",QStringLiteral("\U00010400\U00010401 Stone")))),QStringList{QStringLiteral("name: \U00010400Stone")});
 }
 // CodeRabbit 4613753585: patterns see the recognized text as shown, the exact
 // regex as typed: case, accents and full-width digits are not folded for them.
 void patternsSeeTheTextAsShown() {
  const auto candidates=words(QStringLiteral("Café | cafe | abc-1 | XYZ-2 | １２３"));
  const auto result=quickRedact::find(candidates,{"list"},patterns({QStringLiteral("^Café$"),R"([A-Z]{3}-\d+)",QStringLiteral("^１２３$")}));
  QCOMPARE(result.skippedPatterns,QList<int>{});
  QCOMPARE(found(candidates,result),(QStringList{QStringLiteral("list: Café"),"list: XYZ-2",QStringLiteral("list: １２３")}));
 }
 // CodeRabbit 4613753575: each subject is made valid once; a lone surrogate in
 // it does not stop the pattern.
 void aLoneSurrogateDoesNotStopAPattern() {
  QList<quickRedact::PatternOutcome> out;
  quickRedact::matchPatterns({QString(QChar(0xd800))+" JIRA-1"},{R"(JIRA-\d)"},[&](quickRedact::PatternOutcome outcome){out.append(outcome);});
  QCOMPARE(out.size(),1);QVERIFY(out.first().finished);QCOMPARE(out.first().hits,(QList<quickRedact::PatternHit>{{0,2,6}}));
 }
 // A pattern that does not compile is named as skipped, never silently empty.
 void aPatternThatDoesNotCompileIsSkipped() {
  const auto candidates=words("JIRA-1 TICKET2");
  const auto result=quickRedact::find(candidates,{"list"},patterns({"(abc",R"(TICKET\d)"}));
  QCOMPARE(found(candidates,result),QStringList{"list: TICKET2"});QCOMPARE(result.skippedPatterns,QList<int>{0});
 }
 // The matcher hook: find sends the subjects and patterns and claims the
 // ranges it gets back; a pattern it does not report is skipped.
 void aMatcherRunsThePatterns() {
  const auto candidates=words("Hammond filed JIRA-9 | and TICKET4");
  QStringList seenSubjects,seenPatterns;
  const quickRedact::PatternMatcher matcher=[&](const QStringList& subjects,const quickRedact::Breaks& breaks,const QStringList& list){
   seenSubjects=subjects;seenPatterns=list;
   QList<quickRedact::PatternOutcome> out;
   quickRedact::matchPatterns(subjects,list,[&](quickRedact::PatternOutcome outcome){if(outcome.pattern==0)out.append(outcome);},breaks);
   return out;
  };
  const auto result=quickRedact::find(candidates,{"list"},quickRedact::Sources{{},{},{"Hammond"},{R"(JIRA-\d)",R"(TICKET\d)"}},2000,{},nullptr,matcher);
  QCOMPARE(seenSubjects,(QStringList{"Hammond filed JIRA-9","and TICKET4","Hammond filed JIRA-9\nand TICKET4"}));QCOMPARE(seenPatterns.size(),2);
  QCOMPARE(found(candidates,result),(QStringList{"list: Hammond","list: JIRA-9"}));QCOMPARE(result.skippedPatterns,QList<int>{1});
  // No patterns: the matcher is never asked.
  bool asked=false;
  quickRedact::find(candidates,{"list","name"},quickRedact::Sources{"someone","",{"Hammond"},{}},2000,{},nullptr,[&](const QStringList&,const quickRedact::Breaks&,const QStringList&){asked=true;return QList<quickRedact::PatternOutcome>{};});
  QVERIFY(!asked);
 }
 // M10: a long entry whose last part misses costs one pass, not one for each
 // way of joining its parts.
 void longNearMissIsFast() {
  QStringList parts;for(char c='a';c<'a'+20;++c)parts.append(QString(QChar(c)));
  const auto entry=parts.join(' ');
  QStringList near=parts.mid(0,19);near.append("x");
  QStringList page;for(int i=0;i<50;++i)page.append(near.join(' '));
  const auto candidates=words(page.join(' '));
  quickRedact::Result result;
  const auto ms=cpuMs([&]{result=quickRedact::find(candidates,{"list"},terms({entry}));});
  QVERIFY2(ms<putgd::test::scaled(200),qPrintable(QString::number(ms)));
  QVERIFY(result.matches.isEmpty());
 }
 // #1897: lines built to make the key rules work hard stay fast with every kind asked for: long runs of
 // token heads, assignments, URL schemes and token-shaped pieces, as one word and as many. A page is its
 // lead, then each unit repeated count times.
 void pathologicalLinesStayFast_data() {
  QTest::addColumn<QString>("lead");QTest::addColumn<QStringList>("units");QTest::addColumn<int>("count");
  QTest::newRow("JWT heads in one word")<<QString()<<QStringList{"eyJ."}<<4000;
  QTest::newRow("token heads in one word")<<QString()<<QStringList{QString("gh")+"p_","sk-","AK"+QString("IA")}<<3000;
  QTest::newRow("token heads as words")<<QString()<<QStringList{QString("gh")+"p_a1B2 "}<<3000;
  QTest::newRow("assignments in one word")<<QString()<<QStringList{",TOKEN=a1B2c3D4"}<<2000;
  QTest::newRow("URL schemes in one word")<<QString()<<QStringList{"postgres://u:"}<<2000;
  QTest::newRow("a long base64 word")<<QString()<<QStringList{"aB3dE5fG7hJ9kL1mN3pQ+/"}<<1000;
  QTest::newRow("many token-shaped words")<<QString()<<QStringList{"aB3dE5fG7h "}<<4000;
  // #1940 (Sol on #1954): many short segments on one row, each with a run, beside hash words.
  QTest::newRow("many separated runs beside hash words")<<QString()<<QStringList{"sha256 ~~ 9f86d081884c7d659a2feaa0c55ad015 ~~ "}<<1500;
  QTest::newRow("many token-shaped lines")<<QString()<<QStringList{"aB3dE5fG7hJ9kL1mN3pQ5rS7tU9vW1xY3 | "}<<300;
  QTest::newRow("a PEM begin and many lines")<<QString("-----BEGIN RSA PRIV")+"ATE KEY----- | "<<QStringList{"aB3dE5fG7hJ9kL1mN3pQ5rS7tU9vW1xY3 | "}<<400;
 }
 // Sol on #1902: the faster search finds what the plain one did.
 void theFastSearchFindsWhatThePlainOneDid() {
  // A hex run whose digits are partly recognition's confusions (| and O read for 1 and 0).
  const auto confused=QString("abcdef||Olabcdef")+"abcdef||Olabcdef";
  QCOMPARE(found(words("value "+confused),QStringList{"key"}),QStringList{"key: value "+confused});
  // A token wrapped over three lines: the third line is covered, though the first token's wrap budget ends before it.
  const auto stripe=QString("sk")+"_li"+"ve_"+"4eC39HqLyjWDarjtT1zdp7dcQ2",hex=QString("9f86d081884c7d659a2feaa0c55ad015");
  QStringList covered;for(const auto& m:found(words(stripe+" | "+hex+" | x7Kq2Lm9Vb4N"),QStringList{"key"}))covered.append(m);
  QVERIFY2(covered.join(' ').contains("x7Kq2Lm9Vb4N"),qPrintable(covered.join(" / ")));
  // Every line starts its own chain: the second line's run reaches a tail the first line's could not (Sol on #1902).
  {const auto page=QString("9f86d081884c7d659a2feaa0c55ad015 | 6311d6de7be2f57b64c74d411a0b379352 | x7Kq2Lm9Vb4N | ")+"z7Kq2Lm9Vb4Nqr7mvs1fg2py6nwj3zr4t51";
   QStringList all;for(const auto& m:found(words(page),QStringList{"key"}))all.append(m);
   QVERIFY2(all.join(' ').contains("z7Kq2Lm9Vb4Nqr7mvs1fg2py6nwj3zr4t51"),qPrintable(all.join(" / ")));}
 }
 // #2112: judged by the thread's CPU time against the same page an eighth as long, not by wall time
 // against a fixed limit, which a busy runner stretched past it. A matcher that costs a page's length
 // takes about 8 times as long on 8 times the page, one that costs its square about 64; the wrap chains
 // of "many token-shaped lines" take about 16.
 void pathologicalLinesStayFast() {
  QFETCH(QString,lead);QFETCH(QStringList,units);QFETCH(int,count);
  const auto page=[&](int repeats){QString out=lead;for(const auto& unit:units)for(int i=0;i<repeats;++i)out+=unit;return words(out);};
  const auto time=[](const QList<RecognizedWord>& candidates){return cpuMs([&]{quickRedact::find(candidates,{"email","phone","ip","card","key"});});};
  const auto whole=page(count),eighth=page(count/8);
  const double wholeMs=time(whole),eighthMs=time(eighth);
  const auto report=QString("%1 words: %2 ms, %3 words: %4 ms").arg(whole.size()).arg(wholeMs,0,'f',1).arg(eighth.size()).arg(eighthMs,0,'f',1);
  qInfo("%s: %s",QTest::currentDataTag(),qPrintable(report));
  QVERIFY2(wholeMs<24*eighthMs,qPrintable(report));
 }
 // M2: progress after the terms and after the patterns, the rest skipped, so a
 // caller that stops waiting keeps what was found.
 void progressCarriesFinishedPatterns() {
  const auto candidates=words("Hammond filed JIRA-9 and TICKET4");
  QList<quickRedact::Result> seen;
  const auto result=quickRedact::find(candidates,{"list"},quickRedact::Sources{{},{},{"Hammond"},{R"(JIRA-\d)",R"(TICKET\d)"}},2000,[&](const quickRedact::Result& partial){seen.append(partial);});
  QCOMPARE(seen.size(),2);
  QCOMPARE(found(candidates,seen.at(0)),QStringList{"list: Hammond"});QCOMPARE(seen.at(0).skippedPatterns,(QList<int>{0,1}));
  QCOMPARE(seen.at(1).matches,result.matches);QCOMPARE(seen.at(1).skippedPatterns,QList<int>{});
 }
 void noBudgetSkipsEveryPattern() {
  const auto candidates=words("Hammond filed JIRA-9");
  const auto result=quickRedact::find(candidates,{"list"},quickRedact::Sources{{},{},{"Hammond"},{R"(JIRA-\d)","x"}},0);
  QCOMPARE(found(candidates,result),QStringList{"list: Hammond"});
  QCOMPARE(result.skippedPatterns,(QList<int>{0,1}));
 }
 // #1840, as putgd-ocr read "Please write to jane.doe@example.com before
 // Friday" and "Contact us. bob@example.com today" in Red Hat Display at 10 px:
 // the address split after its dot, or with the dot lost, into two words whose
 // boxes overlap. The match takes both words and the cover reaches over the
 // whole address's ink (x 72 to 176); "us.", a word space before its address,
 // stays out.
 void emailSplitInItsLocalPartIsCoveredWhole_data() {
  QTest::addColumn<QString>("first");QTest::addColumn<QRect>("box");
  QTest::newRow("split at the dot")<<"jane."<<QRect(73,50,22,14);
  QTest::newRow("dot lost")<<"jane"<<QRect(73,50,20,14);
 }
 void emailSplitInItsLocalPartIsCoveredWhole() {
  QFETCH(QString,first);QFETCH(QRect,box);
  const QList<RecognizedWord> page{{"Please",QRect(6,52,29,9),90,0},{"write",QRect(37,53,22,8),90,0},{"to",QRect(61,50,9,14),90,0},{first,box,90,0},
   {"doe@example.com",QRect(91,52,86,10),90,0},{"before",QRect(179,52,30,9),90,0},{"Friday",QRect(211,52,27,10),90,0},
   {"Contact",QRect(6,96,36,9),90,1},{"us.",QRect(44,98,12,7),90,1},{"bob@example.com",QRect(58,96,85,10),90,1}};
  QCOMPARE(found(page,QStringList{"email"}),(QStringList{"email: "+first+" doe@example.com","email: bob@example.com"}));
  const auto matches=quickRedact::find(page,{"email"});
  QRect covered;for(const auto& mark:quickRedact::marks(page,matches.first(),QRect(0,0,260,140)))covered=covered.united(mark);
  QVERIFY(covered.left()<=72&&covered.right()>=176);
  // Split twice, each pair of boxes overlapping by a pixel; "Mail" only touches.
  const QList<RecognizedWord> twice{{"Mail",QRect(0,0,40,20),90,0},{"jane.",QRect(40,0,40,20),90,0},{"q.",QRect(79,0,16,20),90,0},{"doe@example.com",QRect(94,0,120,20),90,0}};
  QCOMPARE(found(twice,QStringList{"email"}),QStringList{"email: jane. q. doe@example.com"});
  // Sol on #1840: split after a plus; a fragment the address can't start with stays out.
  const QList<RecognizedWord> plus{{"jane+",QRect(0,0,40,20),90,0},{"tag@example.com",QRect(39,0,120,20),90,0}};
  QCOMPARE(found(plus,QStringList{"email"}),QStringList{"email: jane+ tag@example.com"});
  // Sol on #1840: an address ending a sentence before a split one keeps them apart.
  const QList<RecognizedWord> after{{"alice@example.net.",QRect(0,0,140,20),90,0},{"jane+",QRect(148,0,40,20),90,0},{"tag@example.com",QRect(187,0,120,20),90,0}};
  QCOMPARE(found(after,QStringList{"email"}),(QStringList{"email: alice@example.net.","email: jane+ tag@example.com"}));
  // ...while a dot recognition lost after a domain is still restored before one.
  const QList<RecognizedWord> lost{{"alice@example",QRect(0,0,104,20),90,0},{"com",QRect(112,0,24,20),90,0},{"bob@example.org",QRect(135,0,120,20),90,0}};
  QCOMPARE(found(lost,QStringList{"email"}),(QStringList{"email: alice@example com","email: bob@example.org"}));
  // #1930: a word of letters far along the row is no lost last label (read off a bar chart, 648 px apart).
  const QList<RecognizedWord> far{{"s@525",QRect(237,1227,326,85),0,0},{"ia",QRect(1211,1226,118,86),52,0}};
  QCOMPARE(found(far,QStringList{"email"}),QStringList{});
  // ...nor after a legend's square colour swatch read as "W@W", its label beside it.
  const QList<RecognizedWord> swatch{{"W@W",QRect(343,597,25,25),47,0},{"Egress",QRect(384,604,80,29),92,0},{"$25,794",QRect(481,604,100,25),93,0}};
  QCOMPARE(found(swatch,QStringList{"email"}),QStringList{});
  // Narrow addresses that lost their dot are still restored (Sol on #1932, as Tesseract read them):
  // "i@i" 13 x 10 at 10 px, a numeric name "a@3", and "j@j" before a short "io" six columns on.
  const QList<RecognizedWord> narrow{{"i@i",QRect(0,0,13,10),90,0},{"io",QRect(17,2,8,8),90,0}};
  QCOMPARE(found(narrow,QStringList{"email"}),QStringList{"email: i@i io"});
  const QList<RecognizedWord> numeric{{"a@3",QRect(0,0,26,12),90,0},{"com",QRect(30,3,22,9),90,0}};
  QCOMPARE(found(numeric,QStringList{"email"}),QStringList{"email: a@3 com"});
  const QList<RecognizedWord> serif{{"j@j",QRect(0,0,16,12),90,0},{"io",QRect(22,3,8,6),90,0}};
  QCOMPARE(found(serif,QStringList{"email"}),QStringList{"email: j@j io"});
  // #1975: a logo's word after an icon read as "@" gets no dot: capitalized, or no domain's ending.
  const QList<RecognizedWord> logo{{"cri@Duzz",QRect(0,0,64,20),40,0},{"Live",QRect(70,0,32,20),90,0}};
  QCOMPARE(found(logo,QStringList{"email"}),QStringList{});
  const QList<RecognizedWord> word{{"WViIg@tio",QRect(0,0,72,20),40,0},{"lieve",QRect(78,0,40,20),90,0}};
  QCOMPARE(found(word,QStringList{"email"}),QStringList{});
  const QList<RecognizedWord> upper{{"OPS@EXAMPLE",QRect(0,0,96,20),90,0},{"COM",QRect(102,0,30,20),90,0}};
  QCOMPARE(found(upper,QStringList{"email"}),QStringList{"email: OPS@EXAMPLE COM"});
  // #1942: a word before an @-mention stands at least half a line's height off; it joins nothing.
  const QList<RecognizedWord> mention{{"thanks",QRect(0,0,48,20),90,0},{"@jane.doe",QRect(60,0,72,20),90,0}};
  QCOMPARE(found(mention,QStringList{"email"}),QStringList{});
  const QList<RecognizedWord> split{{"zoe.sato8",QRect(0,0,72,22),90,0},{"@wayne-corp.ai",QRect(78,0,112,22),90,0}};
  QCOMPARE(found(split,QStringList{"email"}),QStringList{"email: zoe.sato8 @wayne-corp.ai"});
  const QList<RecognizedWord> handle{{"@support.",QRect(0,0,72,20),90,0},{"jane+",QRect(80,0,40,20),90,0},{"tag@example.com",QRect(119,0,120,20),90,0}};
  QCOMPARE(found(handle,QStringList{"email"}),QStringList{"email: jane+ tag@example.com"});
  const QList<RecognizedWord> dash{{"-to",QRect(0,0,24,20),90,0},{"bob@example.com",QRect(23,0,120,20),90,0}};
  QCOMPARE(found(dash,QStringList{"email"}),QStringList{"email: bob@example.com"});
  // A word another kind matches stays with that kind: the card keeps its last group.
  const QList<RecognizedWord> card{{"4111",QRect(0,0,32,20),90,0},{"1111",QRect(40,0,32,20),90,0},{"1111",QRect(80,0,32,20),90,0},{"1111",QRect(120,0,32,20),90,0},{"doe@example.com",QRect(150,0,120,20),90,0}};
  QCOMPARE(found(card,QStringList{"email","card"}),(QStringList{"card: 4111 1111 1111 1111","email: doe@example.com"}));
 }
 // #3240: PaddleOCR cuts 11 px text at any letter, and both parts of a card number or a local part at once.
 void smallTextCutIntoPieces() {
  const auto at=[](const QString& text,int x,int width){return RecognizedWord{text,QRect(x,60,width,14),100,0};};
  const QList<RecognizedWord> card{at("with",97,17),at("999",120,18),at("9998905176763",139,80),at("last",221,19)},apart{at("999",120,18),at("9998905176763",143,80)};
  QCOMPARE(found(card,QStringList{"card"}),QStringList{"card: 999 9998905176763"});
  // A space apart they stay two numbers.
  QCOMPARE(found(apart,QStringList{"card"}),QStringList{});
  const QList<RecognizedWord> email{at("write",78,25),at("to",104,12),at("jane.ro",118,38),at("e29",155,20),at("@mail.example.net",176,97),at("about",275,33)};
  QCOMPARE(found(email,QStringList{"email"}),QStringList{"email: jane.ro e29 @mail.example.net"});
  // #2921: small-type card splits have 2 px gaps (~0.12-0.20 of line height) or a short tight box next to a taller one,
  // and must be claimed as one card rather than half-covered as a phone.
  const auto box=[](const QString& text,int x,int width,int height){return RecognizedWord{text,QRect(x,60,width,height),100,0};};
  const QList<RecognizedWord> tightCard{box("with",97,24,12),box("9999993961",125,67,11),box("601945",194,41,11),box("last",238,20,12)};
  QCOMPARE(found(tightCard,QStringList{"card","phone"}),QStringList{"card: 9999993961 601945"});
  const QList<RecognizedWord> threePart{box("with",102,20,16),box("9999993961",126,68,16),box("601",195,17,16),box("945",214,20,16),box("last",238,20,16)};
  QCOMPARE(found(threePart,QStringList{"card","phone"}),QStringList{"card: 9999993961 601 945"});
  const QList<RecognizedWord> mixedHeight{box("37",562,12,8),box("2856928693378",575,77,15)};
  QCOMPARE(found(mixedHeight,QStringList{"card","phone"}),QStringList{"card: 37 2856928693378"});
  // A hyphenated card cut inside a group at <= 0.10*minH stays covered (#3240).
  const QList<RecognizedWord> dashedCut{at("4111-1111-11",10,80),at("11-1111",91,50)};
  QCOMPARE(found(dashedCut,QStringList{"card"}),QStringList{"card: 4111-1111-11 11-1111"});
  // Dashed timestamps, international phone numbers with '+', real-spaced IMEIs (0.25*h), and a freak tall box stay excluded.
  const QList<RecognizedWord> stamp{box("2026-06-23",10,70,16),box("23-28-20.png",82,80,16)};
  QCOMPARE(found(stamp,QStringList{"card"}),QStringList{});
  const QList<RecognizedWord> intlPhone{box("+86",10,24,16),box("13415148487",36,80,16)};
  QCOMPARE(found(intlPhone,QStringList{"card","phone"}),QStringList{"phone: +86 13415148487"});
  const QList<RecognizedWord> splitPlus{box("+",10,6,16),box("86",17,16,16),box("13415148487",35,80,16)};
  QCOMPARE(found(splitPlus,QStringList{"card"}),QStringList{});
  const QList<RecognizedWord> imei{box("49",25,14,16),box("762691",43,41,16),box("738504",86,43,16),box("1",131,6,16)};
  QCOMPARE(found(imei,QStringList{"card"}),QStringList{});
  const QList<RecognizedWord> tallBox{box("999",120,18,10),box("9998905176763",148,80,100)};
  QCOMPARE(found(tallBox,QStringList{"card"}),QStringList{});
 }
 // #2331: overlapping low-confidence OCR noise on text-free photos must not glue into an unprefixed
 // key.run, and ultra-flat texture strips must not bridge wide gaps; regularly spaced faint fragmented
 // keys, overlapping low-confidence known-prefix keys, zero-confidence synthetic keys, and
 // high-confidence duplicate token reads still match.
 void photoNoiseFragmentsDoNotFireKeyRun() {
  const auto b36=base64Of("n2331",36);
  const auto slice=[&](const QList<int>& lens){
   QStringList out;int at=0;
   for(const int n:lens){out.append(b36.mid(at,n));at+=n;}
   return out;
  };
  // Exact #2331 failure shape: 14 short fragments across 5 OCR lines with 6 horizontal box overlaps,
  // low confidences (0..42, mean 19), and an ultra-flat 87x10 strip.
  const auto pieces14=slice({3,2,2,2,2,6,3,3,3,1,2,2,2,3});
  const QList<RecognizedWord> photoNoise{
   {pieces14.at(0),QRect(10,100,61,5),0,54},
   {pieces14.at(1),QRect(65,101,1,1),20,62},
   {pieces14.at(2),QRect(72,100,18,6),18,67},
   {pieces14.at(3),QRect(75,100,20,6),13,54},
   {pieces14.at(4),QRect(98,100,18,6),22,54},
   {pieces14.at(5),QRect(120,100,48,8),28,54},
   {pieces14.at(6),QRect(172,100,30,6),25,54},
   {pieces14.at(7),QRect(176,100,24,6),20,63},
   {pieces14.at(8),QRect(180,100,24,6),20,64},
   {pieces14.at(9),QRect(206,100,8,6),15,54},
   {pieces14.at(10),QRect(216,100,87,10),0,67},
   {pieces14.at(11),QRect(230,100,20,6),42,54},
   {pieces14.at(12),QRect(232,100,20,6),0,64},
   {pieces14.at(13),QRect(256,100,24,6),43,54},
  };
  QCOMPARE(found(photoNoise,QStringList{"key"}),QStringList{});
  // Same overlapping fragments even if all share one OCR line (both low-confidence and omitted confidence=0).
  auto sameLine=photoNoise;for(auto& w:sameLine)w.line=0;
  QCOMPARE(found(sameLine,QStringList{"key"}),QStringList{});
  auto sameLineNoConf=sameLine;for(auto& w:sameLineNoConf)w.confidence=0;
  QCOMPARE(found(sameLineNoConf,QStringList{"key"}),QStringList{});
  // Ultra-flat texture strip (87x10 px for 2 chars) must not inflate the gap threshold to bridge 112 px
  // between two halves (< 32 chars each) that only pass base64Run() if glued together.
  const QList<RecognizedWord> flatStrip{
   {b36.left(16),QRect(0,100,128,10),90,0},
   {b36.mid(16,2),QRect(132,100,87,10),90,0},
   {b36.mid(18),QRect(330,100,144,10),90,0},
  };
  QCOMPARE(found(flatStrip,QStringList{"key"}),QStringList{});
  // Positive recall guards:
  // 1. Regularly spaced, non-overlapping faint fragmented key (12 3-char pieces, conf 15..21) stays covered (Sol S1).
  const auto pieces12=slice({3,3,3,3,3,3,3,3,3,3,3,3});
  QList<RecognizedWord> faintFragmented;
  for(int i=0;i<pieces12.size();++i)faintFragmented.append({pieces12.at(i),QRect(i*28,100,24,14),15+(i%3)*3,0});
  QCOMPARE(found(faintFragmented,QStringList{"key"}),QStringList{"key: "+pieces12.join(' ')});
  // 2. Real faint/low-confidence key in 2 pieces still matches.
  const QList<RecognizedWord> faintKey{
   {b36.left(18),QRect(0,100,144,14),18,0},
   {b36.mid(18),QRect(148,100,144,14),20,0},
  };
  QCOMPARE(found(faintKey,QStringList{"key"}),QStringList{"key: "+b36.left(18)+" "+b36.mid(18)});
  // 3. Synthetic non-overlapping split key with omitted confidence (0) still matches.
  auto zeroConfSplit=faintFragmented;for(auto& w:zeroConfSplit)w.confidence=0;
  QCOMPARE(found(zeroConfSplit,QStringList{"key"}),QStringList{"key: "+pieces12.join(' ')});
  // 4. High-confidence overlapping duplicate reading of a real key across lines still matches.
  const QList<RecognizedWord> dupRead{
   {b36.left(18),QRect(0,100,144,14),82,0},
   {b36.left(18),QRect(2,100,144,14),86,1},
   {b36.mid(18),QRect(148,100,144,14),84,0},
   {b36.mid(18),QRect(150,100,144,14),88,1},
  };
  QCOMPARE(found(dupRead,QStringList{"key"}).size(),qsizetype(1));
  // 5. Real 3-piece key whose first OCR box spans its two inner pieces at low confidence stays covered.
  const QList<RecognizedWord> spanningBox{
   {b36.left(18),QRect(10,100,320,15),41,0},
   {b36.mid(18,1),QRect(160,98,6,18),24,0},
   {b36.mid(19),QRect(170,100,150,15),28,0},
  };
  QCOMPARE(found(spanningBox,QStringList{"key"}),QStringList{"key: "+b36.left(18)+" "+b36.mid(18,1)+" "+b36.mid(19)});
  // 6. Fragmented 8-piece key where one oversized OCR box (leading or interior) overlaps neighbours stays covered (Sol S1 R2/R3).
  const auto b32=base64Of("n2331",32);
  QList<RecognizedWord> singleOversized;QStringList parts8;
  for(int i=0;i<8;++i){
   const auto part=b32.mid(i*4,4);parts8.append(part);
   singleOversized.append({part,i==0?QRect(0,100,110,14):QRect(36*i,100,32,14),42,0});
  }
  QCOMPARE(found(singleOversized,QStringList{"key"}),QStringList{"key: "+parts8.join(' ')});
  // Oversized interior box (i=3) overlapping both its predecessor (i=2) and its successor (i=4).
  QList<RecognizedWord> interiorOversized;
  for(int i=0;i<8;++i){
   const QRect box=i==3?QRect(36*2+8,100,108,14):QRect(36*i,100,32,14);
   interiorOversized.append({parts8.at(i),box,42,0});
  }
  QCOMPARE(found(interiorOversized,QStringList{"key"}),QStringList{"key: "+parts8.join(' ')});
  // 7. Known-prefix key whose prefix and body occupy overlapping, low-confidence boxes from different
  // source lines still matches (Sol S2: overlap guard applies to unprefixed key.run only).
  const auto awsPrefix=QString("AK")+"IA",awsBody=QString("IOSFODNN7")+"EXAMPLE";
  const QList<RecognizedWord> overlappingAws{
   {awsPrefix,QRect(10,100,32,14),15,0},
   {awsBody,QRect(14,100,128,14),18,1},
  };
  QCOMPARE(found(overlappingAws,QStringList{"key"}),QStringList{"key: "+awsPrefix+" "+awsBody});
 }
 // #2332: a larger KPI metric beside a smaller subtitle count must not join into a phone number;
 // uniform-size local phone numbers, proportional narrow "1" phones, punctuated/international forms,
 // and CSV-glued phone numbers keep matching.
 void mismatchedMetricIsNoPhone() {
  // Exact #2332 geometry: bold metric "7O7" (and live OCR "77") beside smaller subtitle "10312 open matches".
  const QList<RecognizedWord> kpiMisread{
   {"7O7",QRect(546,93,28,12),71,0},
   {"10312",QRect(581,97,30,10),59,0},
   {"open",QRect(617,97,24,10),90,0},
   {"matches",QRect(646,97,42,10),90,0},
  };
  QCOMPARE(found(kpiMisread,QStringList{"phone"}),QStringList{});
  auto kpiLive=kpiMisread;kpiLive[0].text="77";
  QCOMPARE(found(kpiLive,QStringList{"phone"}),QStringList{});
  // Mismatched font size on a 4+5 count: columnGap breaks the join.
  const QList<RecognizedWord> kpiLarger{
   {"4200",QRect(100,100,64,24),90,0},
   {"10312",QRect(176,112,35,12),90,0},
  };
  QCOMPARE(found(kpiLarger,QStringList{"phone"}),QStringList{});
  // Positive recall guards:
  // 1. Uniform-size unlabelled local phone shapes stay covered (Sol S3).
  QCOMPARE(found(words("707 10312"),QStringList{"phone"}),QStringList{"phone: 707 10312"});
  QCOMPARE(found(words("77 10312"),QStringList{"phone"}),QStringList{"phone: 77 10312"});
  // 2. Proportional font narrow "1" digits keep the same box height -> still one phone.
  const QList<RecognizedWord> narrowOnes{
   {"888",QRect(0,100,27,14),90,0},
   {"1111",QRect(33,100,16,14),90,0},
  };
  QCOMPARE(found(narrowOnes,QStringList{"phone"}),QStringList{"phone: 888 1111"});
  // 3. Labelled, trunk-0, hyphenated, parenthesized, international, and ordinary spaced phones still match.
  QCOMPARE(found(words("030 10312"),QStringList{"phone"}),QStringList{"phone: 030 10312"});
  QCOMPARE(found(words("707-10312"),QStringList{"phone"}),QStringList{"phone: 707-10312"});
  QCOMPARE(found(words("(707) 10312"),QStringList{"phone"}),QStringList{"phone: (707) 10312"});
  QCOMPARE(found(words("+49 30 12345"),QStringList{"phone"}),QStringList{"phone: +49 30 12345"});
  QCOMPARE(found(words("7946 0958"),QStringList{"phone"}),QStringList{"phone: 7946 0958"});
  QCOMPARE(found(words("555 123 4567"),QStringList{"phone"}),QStringList{"phone: 555 123 4567"});
  // 4. Phone joined to a CSV-glued trailing word with an abnormally wide OCR box stays whole.
  const QList<RecognizedWord> csvPhone{
   {"Haddad,020",QRect(10,100,80,14),90,0},
   {"7946",QRect(96,100,32,14),90,0},
   {"0321,alice@example.com",QRect(134,100,360,16),90,0},
  };
  QCOMPARE(found(csvPhone,QStringList{"phone"}),QStringList{"phone: Haddad,020 7946 0321,alice@example.com"});
 }
 // #3791: a prefixed token wrapped inside an HTTPS/git URL before "@host/path" covers the wrapped
 // tail on the next line as one key match without covering a wrapped path after "@host" or a
 // following shell prompt or unrelated email address.
 void wrappedUrlTokenBeforeHost() {
  const auto pat=QStringLiteral("github")+QStringLiteral("_pat_")+QStringLiteral("11")+hexOf("pat3791a",20)+QLatin1Char('_')+base64Of("pat3791b",59).replace('+','A').replace('/','B');
  const auto head1=QStringLiteral("https://ci:")+pat.left(63);
  const auto tail1=pat.mid(63)+QStringLiteral("@github.com/northwind/payments.git");
  // 1. 30-char wrapped tail with (push) separate or glued by OCR: covered under both key-only and all.
  QCOMPARE(found(words("origin "+head1+" | "+tail1+" (push)"),QStringList{"key"}),QStringList{"key: "+head1+" "+tail1});
  QCOMPARE(found(words("origin "+head1+" | "+tail1+" (push)"),all),QStringList{"key: "+head1+" "+tail1});
  QCOMPARE(found(words("origin "+head1+" | "+tail1+"(push)"),all),QStringList{"key: "+head1+" "+tail1+"(push)"});
  // 2. 17-char wrapped tail with long repository path exceeding 1.5x token length if path were counted.
  const auto head2=QStringLiteral("https://bot:")+pat.left(76);
  const auto tail2=pat.mid(76)+QStringLiteral("@github.com/acme-labs-organization/very-long-billing-worker-repository.git(fetch)");
  QCOMPARE(found(words("origin "+head2+" | "+tail2),all),QStringList{"key: "+head2+" "+tail2});
  // 3. Short wrapped tail (5 chars) before @host/path.
  const auto head3=QStringLiteral("https://ci:")+pat.left(88);
  const auto tail3=pat.mid(88)+QStringLiteral("@github.com/acme/app.git");
  QCOMPARE(found(words("origin "+head3+" | "+tail3+" (push)"),QStringList{"key"}),QStringList{"key: "+head3+" "+tail3});
  // 4. Three-line wrap inside an open URL authority.
  const auto mid=pat.mid(45,30);
  const auto tail4=pat.mid(75)+QStringLiteral("@github.com/northwind/payments.git");
  QCOMPARE(found(words("origin https://ci:"+pat.left(45)+" | "+mid+" | "+tail4+" (fetch)"),QStringList{"key"}),
           QStringList{"key: https://ci:"+pat.left(45)+" "+mid+" "+tail4});
  // 5. Negative guards:
  // a) Wrapped repository path AFTER "@host" already closed the token stays visible.
  const auto ghp=QStringLiteral("gh")+QStringLiteral("p_")+hexOf("ghp3791",36);
  const auto closed=QStringLiteral("https://ci-runner:")+ghp+QStringLiteral("@gitlab.acme-labs.example/plat");
  QCOMPARE(found(words("upstream "+closed+" | form/billing-worker.git (fetch)"),all),QStringList{"key: "+closed});
  // b) Wrap right before "@github.com" has no secret tail on line 2.
  QCOMPARE(found(words("origin https://ci:"+pat+" | @github.com/northwind/payments.git"),QStringList{"key"}),QStringList{"key: https://ci:"+pat});
  // c) Shell prompt on the next line stays visible.
  QCOMPARE(found(words("origin "+head1+" | patrick@nixos66:~/src/payments$ ls"),QStringList{"key"}),QStringList{"key: "+head1});
  // d) Unrelated lowercase email address on the next line is not swallowed into the key match.
  QCOMPARE(found(words("origin "+head1+" | alice.smith@example.com"),QStringList{"key"}),QStringList{"key: "+head1});
  // e) Separate prefixed token on the next line stays its own match.
  const auto ghp2=QStringLiteral("gh")+QStringLiteral("p_")+hexOf("ghp3791b",36);
  QCOMPARE(found(words("origin "+head1+" | "+ghp2+"@github.com/a/b.git"),QStringList{"key"}),
           (QStringList{"key: "+head1,"key: "+ghp2+"@github.com/a/b.git"}));
 }
 // #3776: wrapped Slack, Discord, Teams, and Zapier webhook URLs stay covered across line wraps
 // (including multi-line wraps, quoted .env assignments, and pages with a sidebar column) without
 // covering ordinary prose on the next line or masked/incomplete URLs.
 void wrappedWebhookUrls() {
  const auto slackSecret=base64Of("slack3776",24).replace('+','A').replace('/','B');
  const auto slackBase=QStringLiteral("https://hooks.slack.com/services/T04ABCD12/B05EFGH34/");
  // 1. Slack webhook wrapped after second path segment, followed by ordinary prose on line 3.
  QCOMPARE(found(words(slackBase+" | "+slackSecret+" | Send alerts to ops"),QStringList{"key"}),
           QStringList{"key: "+slackBase+" "+slackSecret});
  QCOMPARE(found(words(slackBase+" | "+slackSecret+" | Send alerts to ops"),all),
           QStringList{"key: "+slackBase+" "+slackSecret});
  // 2. Slack webhook wrapped inside a quoted .env assignment.
  QCOMPARE(found(words("SLACK_WEBHOOK=\""+slackBase+" | "+slackSecret+"\" | APP_ENV=production"),QStringList{"key"}),
           QStringList{"key: SLACK_WEBHOOK=\""+slackBase+" "+slackSecret+"\""});
  // 3. Slack webhook wrapped inside the path before B05EFGH34.
  QCOMPARE(found(words("https://hooks.slack.com/services/T04ABCD12/ | B05EFGH34/"+slackSecret),QStringList{"key"}),
           QStringList{"key: https://hooks.slack.com/services/T04ABCD12/ B05EFGH34/"+slackSecret});
  // 4. Discord webhook wrapped across 3 lines with a short mixed-case tail (no digits) on line 3.
  const auto dMid=base64Of("disc3776",44).replace('+','C').replace('/','D');
  const auto dHead=QStringLiteral("https://discord.com/api/webhooks/1234567890123456789/xYz");
  QCOMPARE(found(words(dHead+" | "+dMid+" | KlMnOpQr | Save webhook"),QStringList{"key"}),
           QStringList{"key: "+dHead+" "+dMid+" KlMnOpQr"});
  // 5. Discord webhook already long enough on line 1 still covers its wrapped tail on line 2.
  const auto dHeadLong=QStringLiteral("https://discord.com/api/webhooks/1234567890123456789/")+dMid.left(16);
  QCOMPARE(found(words(dHeadLong+" | "+dMid.mid(16)+" | Done"),QStringList{"key"}),
           QStringList{"key: "+dHeadLong+" "+dMid.mid(16)});
  // 6. Wrapped Slack webhook inside a main column beside a left navigation sidebar.
  const QList<RecognizedWord> withSidebar{
   {"Webhooks",QRect(20,20,72,16),95,0},
   {slackBase,QRect(240,20,420,16),95,0},
   {"Settings",QRect(20,44,68,16),95,1},
   {slackSecret,QRect(240,44,192,16),95,1},
   {"Billing",QRect(20,68,56,16),95,2},
   {"Overview",QRect(240,68,72,16),95,2},
  };
  QCOMPARE(found(withSidebar,all),QStringList{"key: "+slackBase+" "+slackSecret});
  // 6b. Tesseract-split webhook line and middle line (0.8-1.0 glyph gaps inside URL/token pieces).
  const QList<RecognizedWord> tessSplit{
   {"https://discord.",QRect(170,80,128,14),90,0},
   {"com/api/webhooks",QRect(306,80,128,14),90,0},
   {"/1234567890123456789/xYz",QRect(441,80,192,14),90,0},
   {dMid.left(20),QRect(170,102,160,14),90,1},
   {dMid.mid(20),QRect(337,102,192,14),90,1},
   {"KlMnOpQr",QRect(170,124,64,14),90,2},
   {"Save",QRect(170,146,32,14),90,3},
  };
  QCOMPARE(found(tessSplit,QStringList{"key"}),
           QStringList{"key: https://discord. com/api/webhooks /1234567890123456789/xYz "+dMid.left(20)+" "+dMid.mid(20)+" KlMnOpQr"});
  // 6c. Wrapped right after bare host (Discord, Teams) and wrapped after query "&" (Azure Logic).
  QCOMPARE(found(words("https://discord.com/ | api/webhooks/1234567890123456789/"+dMid.left(20)),QStringList{"key"}),
           QStringList{"key: https://discord.com/ api/webhooks/1234567890123456789/"+dMid.left(20)});
  const auto teamsTail=QStringLiteral("webhookb2/")+hexOf("teams3776a",8)+"-1111-2222-3333-"+hexOf("teams3776b",12)+"@"+hexOf("teams3776c",8);
  QCOMPARE(found(words("https://webhook.office.com/ | "+teamsTail),QStringList{"key"}),
           QStringList{"key: https://webhook.office.com/ "+teamsTail});
  const auto azSig=base64Of("az3776",24).replace('+','A').replace('/','B');
  QCOMPARE(found(words("https://logic.azure.com/workflows/abc/triggers/manual/paths/invoke?sp=%2Ftriggers& | sv=1.0&sig="+azSig),QStringList{"key"}),
           QStringList{"key: https://logic.azure.com/workflows/abc/triggers/manual/paths/invoke?sp=%2Ftriggers& sv=1.0&sig="+azSig});
  // 7. Negative guards: masked webhook, incomplete host + prose, and prose after slash stay visible.
  QCOMPARE(found(words("https://hooks.slack.com/services/T00000000/B00000000/ | "+QString(24,'X')),QStringList{"key"}),QStringList{});
  QCOMPARE(found(words("https://hooks.slack.com/ | Click here for docs"),QStringList{"key"}),QStringList{});
  QCOMPARE(found(words(slackBase+" | documentation"),QStringList{"key"}),QStringList{});
  // 8. Complete webhook on line 1 does not swallow ordinary text or a new URL on line 2.
  QCOMPARE(found(words(slackBase+slackSecret+" | Click Save"),QStringList{"key"}),QStringList{"key: "+slackBase+slackSecret});
 }
 // #3784, #3785: wrapped emails, card numbers, and phone numbers inside one column of a
 // multi-column layout stay covered whole when an adjacent column intervenes in reading order,
 // without joining unrelated stacked table numbers or separate stacked cards/phones.
 void multiColumnWrappedSecrets() {
  // 1. #3784: hyphen-wrapped email in left column with right column at the same height.
  const QList<RecognizedWord> twoColEmail{
   {"Kontakt:",QRect(20,20,64,16),95,0},
   {"lukas.weber@feldstein-",QRect(92,20,176,16),95,0},
   {"IBAN",QRect(480,20,32,16),95,0},
   {"Nordbank",QRect(520,20,64,16),95,0},
   {"gmbh.example",QRect(20,44,96,16),95,1},
   {"BIC",QRect(480,44,24,16),95,1},
   {"COBADEFF",QRect(512,44,64,16),95,1},
  };
  QCOMPARE(found(twoColEmail,QStringList{"email"}),QStringList{"email: lukas.weber@feldstein- gmbh.example"});
  QCOMPARE(found(twoColEmail,all),QStringList{"email: lukas.weber@feldstein- gmbh.example"});
  // 2. #3784: calendar grid with email in middle column, right and left columns intervening.
  const QList<RecognizedWord> calendarEmail{
   {"09:00",QRect(20,20,40,16),95,0},
   {"sam.cho@partner-",QRect(180,20,128,16),95,0},
   {"Room",QRect(460,20,32,16),95,0},
   {"A",QRect(500,20,8,16),95,0},
   {"Sync",QRect(20,44,32,16),95,1},
   {"labs.example",QRect(180,44,96,16),95,1},
   {"Confirmed",QRect(460,44,72,16),95,1},
  };
  QCOMPARE(found(calendarEmail,all),QStringList{"email: sam.cho@partner- labs.example"});
  // 3. #3785: webmail inbox wrapped 16-digit card (4532 7589 1204 / 8818) with date column beside it.
  const QList<RecognizedWord> inboxCard{
   {"Card",QRect(20,20,32,16),95,0},
   {"4532",QRect(60,20,32,16),95,0},
   {"7589",QRect(100,20,32,16),95,0},
   {"1204",QRect(140,20,32,16),95,0},
   {"Yesterday",QRect(540,20,72,16),95,0},
   {"8818",QRect(20,44,32,16),95,1},
   {"confirmed",QRect(60,44,72,16),95,1},
   {"Inbox",QRect(540,44,40,16),95,1},
  };
  QCOMPARE(found(inboxCard,QStringList{"card"}),QStringList{"card: 4532 7589 1204 8818"});
  QCOMPARE(found(inboxCard,all),QStringList{"card: 4532 7589 1204 8818"});
  // 4. #3785: 3-column customer table wrapped card (5425 2334 3010 / 9903) in middle column.
  const QList<RecognizedWord> tableCard{
   {"Alice",QRect(20,20,40,16),95,0},
   {"5425",QRect(180,20,32,16),95,0},
   {"2334",QRect(220,20,32,16),95,0},
   {"3010",QRect(260,20,32,16),95,0},
   {"Last",QRect(440,20,32,16),95,0},
   {"status",QRect(480,20,48,16),95,0},
   {"Smith",QRect(20,44,40,16),95,1},
   {"9903",QRect(180,44,32,16),95,1},
   {"Active",QRect(440,44,48,16),95,1},
  };
  QCOMPARE(found(tableCard,all),QStringList{"card: 5425 2334 3010 9903"});
  // 5. #3785: wrapped international phone (+1 202 555 / 0148) and area-code phone ((415) / 555-0192).
  const QList<RecognizedWord> inboxPhones{
   {"Call",QRect(20,20,32,16),95,0},
   {"+1",QRect(60,20,16,16),95,0},
   {"202",QRect(84,20,24,16),95,0},
   {"555",QRect(116,20,24,16),95,0},
   {"Dec",QRect(520,20,24,16),95,0},
   {"22",QRect(552,20,16,16),95,0},
   {"0148",QRect(20,44,32,16),95,1},
   {"urgent",QRect(60,44,48,16),95,1},
   {"Starred",QRect(520,44,56,16),95,1},
   {"Office",QRect(20,110,48,16),95,2},
   {"(415)",QRect(76,110,40,16),95,2},
   {"10:42",QRect(520,110,40,16),95,2},
   {"AM",QRect(568,110,16,16),95,2},
   {"555-0192",QRect(20,134,64,16),95,3},
   {"desk",QRect(92,134,32,16),95,3},
   {"Read",QRect(520,134,32,16),95,3},
  };
  QCOMPARE(found(inboxPhones,all),(QStringList{"phone: +1 202 555 0148","phone: (415) 555-0192"}));
  // 6. Negative guards: stacked table columns of bare numbers (ports, IDs, counts) must stay visible.
  const QList<RecognizedWord> portTable{
   {"tcp",QRect(20,20,24,16),95,0},
   {"5432",QRect(160,20,32,16),95,0},
   {"4096",QRect(300,20,32,16),95,0},
   {"tcp",QRect(20,44,24,16),95,1},
   {"8443",QRect(160,44,32,16),95,1},
   {"511",QRect(300,44,24,16),95,1},
   {"tcp",QRect(20,68,24,16),95,2},
   {"6379",QRect(160,68,32,16),95,2},
   {"128",QRect(300,68,24,16),95,2},
  };
  QCOMPARE(found(portTable,all),QStringList{});
  // Separate stacked phone numbers in a table column stay separate matches.
  const QList<RecognizedWord> stackedPhones{
   {"Alice",QRect(20,20,40,16),95,0},
   {"+1",QRect(180,20,16,16),95,0},
   {"202",QRect(204,20,24,16),95,0},
   {"555",QRect(236,20,24,16),95,0},
   {"0148",QRect(268,20,32,16),95,0},
   {"Bob",QRect(20,44,24,16),95,1},
   {"+1",QRect(180,44,16,16),95,1},
   {"202",QRect(204,44,24,16),95,1},
   {"555",QRect(236,44,24,16),95,1},
   {"0199",QRect(268,44,32,16),95,1},
  };
  QCOMPARE(found(stackedPhones,all),(QStringList{"phone: +1 202 555 0148","phone: +1 202 555 0199"}));
  // 7. Additional negative guards from corpus replay:
  // a) Complete email ending in a sentence period does not join a stacked email below it.
  const QList<RecognizedWord> dottedEmails{
   {"Contact",QRect(20,20,56,16),95,0},
   {"a@example.com.",QRect(84,20,112,16),95,0},
   {"2026-12-22",QRect(460,20,80,16),95,0},
   {"b@example.org",QRect(20,44,104,16),95,1},
   {"2026-12-23",QRect(460,44,80,16),95,1},
  };
  QCOMPARE(found(dottedEmails,all),(QStringList{"email: a@example.com.","email: b@example.org"}));
  // b) Stacked letter-prefixed IDs (B673-4266 / B879-5872) and stacked 5-digit PIDs stay visible.
  const QList<RecognizedWord> csvIdsAndPids{
   {"B673-4266",QRect(20,20,72,16),95,0},
   {"10392",QRect(240,20,40,16),95,0},
   {"B879-5872",QRect(20,44,72,16),95,1},
   {"21",QRect(100,44,16,16),95,1},
   {"25364",QRect(240,44,40,16),95,1},
   {"10484",QRect(288,44,40,16),95,1},
  };
  QCOMPARE(found(csvIdsAndPids,QStringList{"card"}),QStringList{});
  // c) Wrapped copyright year range (2019- / 2024) in a column stays visible.
  const QList<RecognizedWord> yearRange{
   {"Copyright",QRect(20,20,72,16),95,0},
   {"2019-",QRect(100,20,40,16),95,0},
   {"MIT",QRect(420,20,24,16),95,0},
   {"2024",QRect(20,44,32,16),95,1},
   {"Authors",QRect(60,44,56,16),95,1},
   {"License",QRect(420,44,56,16),95,1},
  };
  QCOMPARE(found(yearRange,all),QStringList{});
  // d) Area code glued after punctuation ("Tel:(415)" / "555-0192") stays covered whole.
  const QList<RecognizedWord> gluedArea{
   {"Tel:(415)",QRect(20,20,72,16),95,0},
   {"10:42",QRect(520,20,40,16),95,0},
   {"AM",QRect(568,20,16,16),95,0},
   {"555-0192",QRect(20,44,64,16),95,1},
   {"desk",QRect(92,44,32,16),95,1},
   {"Read",QRect(520,44,32,16),95,1},
  };
  QCOMPARE(found(gluedArea,QStringList{"phone"}),QStringList{"phone: Tel:(415) 555-0192"});
  // 8. Additional coverage from code review (S1-S4, S6, S8):
  // a) S1: x-height-only Tesseract lower domain ("acme.com", 9 px) under 16 px upper word.
  const QList<RecognizedWord> xHeightEmail{
   {"09:00",QRect(20,20,40,16),95,0},
   {"sam.cho@partner-",QRect(180,20,128,16),95,0},
   {"Room",QRect(460,20,32,16),95,0},
   {"Sync",QRect(20,44,32,16),95,1},
   {"acme.com",QRect(180,48,64,9),95,1},
   {"Done",QRect(460,44,32,16),95,1},
  };
  QCOMPARE(found(xHeightEmail,QStringList{"email"}),QStringList{"email: sam.cho@partner- acme.com"});
  // b) S2: localWrap and right-hand column email wrap (upper = last chunk, lower = middle chunk).
  const QList<RecognizedWord> extraEmails{
   {"Left",QRect(20,20,32,16),95,0},
   {"claire-",QRect(360,20,56,16),95,0},
   {"Row",QRect(20,44,24,16),95,1},
   {"beaumont@atelier.example",QRect(360,44,192,16),95,1},
   {"Right",QRect(620,44,40,16),95,1},
  };
  QCOMPARE(found(extraEmails,QStringList{"email"}),
           QStringList{"email: claire- beaumont@atelier.example"});
  // c) S2: hyphenated card wrap and right-hand column phone wrap.
  const QList<RecognizedWord> moreNumbers{
   {"Card",QRect(20,20,32,16),95,0},
   {"4532-7589-1204-",QRect(60,20,120,16),95,0},
   {"Paid",QRect(460,20,32,16),95,0},
   {"8818",QRect(20,44,32,16),95,1},
   {"Done",QRect(460,44,32,16),95,1},
   {"Left",QRect(20,110,32,16),95,2},
   {"+1",QRect(360,110,16,16),95,2},
   {"202",QRect(384,110,24,16),95,2},
   {"555",QRect(416,110,24,16),95,2},
   {"Row",QRect(20,134,24,16),95,3},
   {"0148",QRect(360,134,32,16),95,3},
   {"Right",QRect(620,134,40,16),95,3},
  };
  QCOMPARE(found(moreNumbers,all),
           (QStringList{"card: 4532-7589-1204- 8818","phone: +1 202 555 0148"}));
  // d) S6: unrelated numeric token before wrapped card or +phone does not block suffix matching.
  const QList<RecognizedWord> suffixNumbers{
   {"Ref",QRect(20,20,24,16),95,0},
   {"2231",QRect(52,20,32,16),95,0},
   {"4532",QRect(92,20,32,16),95,0},
   {"7589",QRect(132,20,32,16),95,0},
   {"1204",QRect(172,20,32,16),95,0},
   {"Paid",QRect(460,20,32,16),95,0},
   {"8818",QRect(20,44,32,16),95,1},
   {"123",QRect(60,44,24,16),95,1},
   {"Done",QRect(460,44,32,16),95,1},
   {"Rm",QRect(20,110,16,16),95,2},
   {"4",QRect(44,110,8,16),95,2},
   {"+1",QRect(60,110,16,16),95,2},
   {"202",QRect(84,110,24,16),95,2},
   {"555",QRect(116,110,24,16),95,2},
   {"Call",QRect(460,110,32,16),95,2},
   {"0148",QRect(20,134,32,16),95,3},
   {"Now",QRect(460,134,24,16),95,3},
  };
  QCOMPARE(found(suffixNumbers,all),
           (QStringList{"card: 4532 7589 1204 8818","phone: +1 202 555 0148"}));
  // e) S2 + S4 + S8 negative guards: empty upper neighbor cell, Items (3) / 100245, and Skills: C++.
  const QList<RecognizedWord> reviewNegs{
   {"Label",QRect(20,20,40,16),95,0},
   {"sam.cho@partner-",QRect(180,20,128,16),95,0},
   {"Row",QRect(20,44,24,16),95,1},
   {"labs.example",QRect(520,44,96,16),95,1},
   {"Items",QRect(20,110,40,16),95,2},
   {"(3)",QRect(68,110,24,16),95,2},
   {"Total",QRect(460,110,40,16),95,2},
   {"100245",QRect(20,134,48,16),95,3},
   {"EUR",QRect(460,134,24,16),95,3},
   {"Skills:",QRect(20,200,56,16),95,4},
   {"C++",QRect(84,200,24,16),95,4},
   {"Team",QRect(460,200,32,16),95,4},
   {"alice@example.com",QRect(20,224,136,16),95,5},
   {"Core",QRect(460,224,32,16),95,5},
   {"Price",QRect(20,290,40,16),95,6},
   {"4.50",QRect(68,290,32,16),95,6},
   {"Status:",QRect(460,290,56,16),95,6},
   {"@oda.lanyon",QRect(20,314,88,16),95,7},
   {"Paid",QRect(460,314,32,16),95,7},
  };
  QCOMPARE(found(reviewNegs,all),QStringList{"email: alice@example.com"});
  // Stacked complete card numbers in a column stay separate matches.
  const QList<RecognizedWord> stackedCards{
   {"4111",QRect(20,20,32,16),95,0},
   {"1111",QRect(60,20,32,16),95,0},
   {"1111",QRect(100,20,32,16),95,0},
   {"1111",QRect(140,20,32,16),95,0},
   {"Visa",QRect(460,20,32,16),95,0},
   {"5555",QRect(20,44,32,16),95,1},
   {"5555",QRect(60,44,32,16),95,1},
   {"5555",QRect(100,44,32,16),95,1},
   {"4444",QRect(140,44,32,16),95,1},
   {"MC",QRect(460,44,16,16),95,1},
  };
  QCOMPARE(found(stackedCards,all),(QStringList{"card: 4111 1111 1111 1111","card: 5555 5555 5555 4444"}));
 }
 // #3789: a labelled password wrapped at a hyphen onto the line below covers both halves as one key
 // match (including in narrow multi-column cards and multi-hyphen wraps) without covering ordinary
 // prose, dates, masked placeholders, or the next field's label.
 void hyphenWrappedLabelledPasswords() {
  // 1. Exact cases from #3789: French and English hyphen-wrapped passwords.
  QCOMPARE(found(words("Mot de passe : Lumiere- | Lyon2026!"),QStringList{"key"}),
           QStringList{"key: Lumiere- Lyon2026!"});
  QCOMPARE(found(words("Mot de passe : Soleil- | Marseille2026!"),all),
           QStringList{"key: Soleil- Marseille2026!"});
  QCOMPARE(found(words("Password: Harbor- | Bridge2026!"),QStringList{"key"}),
           QStringList{"key: Harbor- Bridge2026!"});
  // 2. Multi-column booking card with Tesseract-style tight ink boxes (16 px above 24-25 px descender box).
  const QList<RecognizedWord> twoColCard{
   {"Mot",QRect(20,20,24,15),95,0},
   {"de",QRect(52,20,16,15),95,0},
   {"passe",QRect(76,22,40,15),95,0},
   {":",QRect(124,20,8,15),95,0},
   {"Lumiere-",QRect(140,20,64,16),95,0},
   {"Chambre",QRect(420,20,56,16),95,0},
   {"412",QRect(484,20,24,16),95,0},
   {"Lyon2026!",QRect(20,48,72,24),95,1},
   {"Check-out",QRect(420,48,72,16),95,1},
   {"11:00",QRect(500,48,40,16),95,1},
  };
  QCOMPARE(found(twoColCard,all),QStringList{"key: Lumiere- Lyon2026!"});
  // 3. Three-line hyphen wrap, short prefix, and word-plus-year password (S2).
  QCOMPARE(found(words("Password: Harbor- | Lyon- | 2026!"),QStringList{"key"}),
           QStringList{"key: Harbor- Lyon- 2026!"});
  QCOMPARE(found(words("Password: Go- | Bridge2026!"),QStringList{"key"}),
           QStringList{"key: Go- Bridge2026!"});
  QCOMPARE(found(words("Password: Winter- | 2026"),QStringList{"key"}),
           QStringList{"key: Winter- 2026"});
  // 4. Trailing parenthetical note on line 2 stays visible while the strong password half is covered.
  QCOMPARE(found(words("Mot de passe : Lumiere- | Lyon2026! (temporaire)"),QStringList{"key"}),
           QStringList{"key: Lumiere- Lyon2026!"});
  // 5. Column isolation (S3): right-column password ignores left-column strong word, and a password
  // with nothing under it does not pull a strong word from the right column.
  const QList<RecognizedWord> rightColCard{
   {"Notes",QRect(20,20,40,16),95,0},
   {"Password:",QRect(420,20,72,16),95,0},
   {"Harbor-",QRect(500,20,56,16),95,0},
   {"Lyon2026!",QRect(20,44,72,16),95,1},
   {"Bridge2026!",QRect(420,44,88,16),95,1},
  };
  QCOMPARE(found(rightColCard,QStringList{"key"}),QStringList{"key: Harbor- Bridge2026!"});
  const QList<RecognizedWord> emptyBelowCard{
   {"Mot",QRect(20,20,24,16),95,0},
   {"de",QRect(52,20,16,16),95,0},
   {"passe",QRect(76,20,40,16),95,0},
   {":",QRect(124,20,8,16),95,0},
   {"Lumiere-",QRect(140,20,64,16),95,0},
   {"Details",QRect(420,20,56,16),95,0},
   {"Marseille2026!",QRect(420,44,112,16),95,1},
  };
  QCOMPARE(found(emptyBelowCard,QStringList{"key"}),QStringList{"key: Lumiere-"});
  // 6. Negative guards:
  // a) Prose wrapped at a hyphen ("Password: auto- / generated on first login") does not pull line 2.
  QCOMPARE(found(words("Password: auto- | generated on first login"),QStringList{"key"}),
           QStringList{"key: auto-"});
  // b) Next field's label (spaced or single-word chunk like PIN), ISO date, and masked tail stay uncovered.
  QCOMPARE(found(words("Password: Harbor- | Username: alice"),QStringList{"key"}),
           QStringList{"key: Harbor-"});
  const QList<RecognizedWord> formNextLabel{
   {"Password:",QRect(20,20,72,16),95,0},
   {"Harbor-",QRect(200,20,56,16),95,0},
   {"PIN",QRect(20,44,24,16),95,1},
   {"4821",QRect(200,44,32,16),95,1},
  };
  QCOMPARE(found(formNextLabel,QStringList{"key"}),
           (QStringList{"key: Harbor-","key: 4821"}));
  QCOMPARE(found(words("Password: Harbor- | 2026-12-24"),QStringList{"key"}),
           QStringList{"key: Harbor-"});
  QCOMPARE(found(words("Password: Harbor- | 2026."),QStringList{"key"}),
           QStringList{"key: Harbor-"});
  QCOMPARE(found(words("Password: Harbor- | ****"),QStringList{"key"}),
           QStringList{"key: Harbor-"});
 }
 // The five kinds are unchanged with the new sources beside them.
 void builtInKindsIgnoreTheSources() {
  const auto candidates=words("Write to jane.doe@example.co.uk or call +44 20 7946 0958 | Patrick Hudson");
  const auto result=quickRedact::find(candidates,all,quickRedact::Sources{"phudson","Patrick Hudson",{"Patrick Hudson"},{"Patrick"}});
  QCOMPARE(result.matches,quickRedact::find(candidates,all));
 }
 // #3786: IBAN bank account numbers covered whole under the card category by country length
 // and ISO 7064 mod-97-10 checksum, including grouped, compact, wrapped once, and O/0 or I/l/1
 // OCR slips when the checksum still proves it; invalid checksums and non-IBAN IDs stay readable.
 void ibanNumbers() {
  // German (grouped, compact, and Luhn-overlapping trailing digits covered from DE44 to 31).
  QCOMPARE(found(words("IBAN: DE89 3704 0044 0532 0130 00"),all),QStringList{"card: DE89 3704 0044 0532 0130 00"});
  QCOMPARE(found(words("IBAN: DE89370400440532013000"),all),QStringList{"card: DE89370400440532013000"});
  QCOMPARE(found(words("Konto DE44 5001 0517 5407 3249 31."),all),QStringList{"card: DE44 5001 0517 5407 3249 31."});
  // French (grouped and compact).
  QCOMPARE(found(words("RIB FR76 3000 6000 0112 3456 7890 189"),all),QStringList{"card: FR76 3000 6000 0112 3456 7890 189"});
  QCOMPARE(found(words("RIB FR7630006000011234567890189"),all),QStringList{"card: FR7630006000011234567890189"});
  // British (grouped and compact, with alphabetic bank code).
  QCOMPARE(found(words("Account GB29 NWBK 6016 1331 9268 19"),all),QStringList{"card: GB29 NWBK 6016 1331 9268 19"});
  QCOMPARE(found(words("Account GB29NWBK60161331926819"),all),QStringList{"card: GB29NWBK60161331926819"});
  // Glued punctuation and 4-char hyphenated grouping.
  QCOMPARE(found(words("IBAN:DE89 3704 0044 0532 0130 00"),QStringList{"card"}),QStringList{"card: IBAN:DE89 3704 0044 0532 0130 00"});
  QCOMPARE(found(words("DE89-3704-0044-0532-0130-00"),QStringList{"card"}),QStringList{"card: DE89-3704-0044-0532-0130-00"});
  // Wrapped once (single-column, multi-column, and bordered table cell).
  QCOMPARE(found(words("IBAN: DE89 3704 0044 | 0532 0130 00"),all),QStringList{"card: DE89 3704 0044 0532 0130 00"});
  QCOMPARE(found(words("DE89 3704 0044 ~~~~ Paid | 0532 0130 00 ~~~~ EUR"),all),QStringList{"card: DE89 3704 0044 0532 0130 00"});
  QCOMPARE(found(words("DE89 3704 0044 0532 0130 │ Status: Paid | 00 │ Amount: 149.00"),all),QStringList{"card: DE89 3704 0044 0532 0130 00"});
  // OCR slips (O/0, I/1, l/1) accepted only when mod-97 proves it.
  QCOMPARE(found(words("DE89 37O4 OO44 0532 0I30 00"),all),QStringList{"card: DE89 37O4 OO44 0532 0I30 00"});
  QCOMPARE(found(words("GB29 NWBK 6O16 l331 9268 I9"),all),QStringList{"card: GB29 NWBK 6O16 l331 9268 I9"});
  QCOMPARE(found(words("DE88 37O4 OO44 0532 0I30 00"),all),QStringList{});
  // Wrong checksums stay readable.
  QCOMPARE(found(words("DE88 3704 0044 0532 0130 00"),all),QStringList{});
  QCOMPARE(found(words("DE88370400440532013000"),all),QStringList{});
  QCOMPARE(found(words("FR75 3000 6000 0112 3456 7890 189"),all),QStringList{});
  QCOMPARE(found(words("GB28 NWBK 6016 1331 9268 19"),QStringList{"card"}),QStringList{});
  QCOMPARE(found(words("GB28NWBK60161331926819"),all),QStringList{});
  // Wrong length and non-IBAN identifiers (order/serial/tracking/UUID/hash) stay readable.
  QCOMPARE(found(words("DE89 3704 0044 0532 0130"),QStringList{"card"}),QStringList{});
  QCOMPARE(found(words("Order ORD-2026-00440532013000 | Track 1Z999AA10123456784 | UUID 550e8400-e29b-41d4-a716-446655440000"),QStringList{"card"}),QStringList{});
  QCOMPARE(found(words("sha256 "+hexOf("iban3786",64)),QStringList{"card"}),QStringList{});
 }
 // #3779: password query parameters in video-meeting and web links (single-line and wrapped)
 // are covered under Keys and tokens while keeping the rest of the link readable, and labelled
 // "Passcode: ..." lines next to invites are covered too; shell PWD paths and ordinary links stay visible.
 void meetingLinkPasscodes() {
  const QString p1=QString("R7k2")+"mPq9"+"xWn4";
  const QString p2=QString("K8m3")+"pWx7"+"qVn2";
  const QString p3=QString("V9x4")+"mKt7"+"qBp2";
  const QString p4=QString("H2r7")+"zFn4"+"cLj8";
  const QString pLong=QString("aBcDeFgH")+"1234567890"+"IjKlMnOpQrStUv.1";
  // 1. Single-line meeting links: matched under key, and markBoxes covers only the value.
  const QString zoom="https://meet.northwind.example/j/84920173645?pwd="+p1;
  const QList<RecognizedWord> oneLine{{zoom,QRect(20,40,488,16),95,0}};
  const auto mZoom=quickRedact::find(oneLine,all);
  QCOMPARE(found(oneLine,all),QStringList{"key: "+zoom});
  QCOMPARE(mZoom.size(),1);
  const auto zoomBoxes=quickRedact::markBoxes(oneLine,mZoom.first(),QRect(0,0,700,120));
  QCOMPARE(zoomBoxes.size(),1);
  // The host and meeting path (first ~360 px) remain uncovered; the passcode at the right end is covered.
  QVERIFY(zoomBoxes.first().mark.left()>300);
  QVERIFY(zoomBoxes.first().mark.right()>=oneLine.first().rect.right());

  // Other password parameter names meeting links use (passcode, password, pw, pass, pin, Teams /meet/?p=).
  for(const QString& url:{
   QString("https://meet.acme-labs.example/j/92847163520?passcode=482913"),
   QString("https://meet.acme-labs.example/j/92847163520?password=")+p2,
   QString("https://acme.webex.example/meet/room?pw=")+p2,
   QString("https://meet.acme-labs.example/room?pass=")+p1.left(8),
   QString("https://meet.acme-labs.example/room?pin=482913"),
   QString("https://meet.acme-labs.example/room?meeting_passcode=482913"),
   QString("https://teams.microsoft.com/meet/284910374612?p=")+p1,
   QString("meet.northwind.example/j/84920173645?pwd=")+p1,
  }){
   QCOMPARE(found(words(url),all),QStringList{"key: "+url});
  }

  // Long 32-char encrypted Zoom pwd= keeps the host/path readable instead of covering the whole URL as a base64 run.
  const QString longZoom="https://us02web.zoom.example/j/84920173645?pwd="+pLong;
  const QList<RecognizedWord> longOne{{longZoom,QRect(20,40,616,16),95,0}};
  const auto mLong=quickRedact::find(longOne,QStringList{"key"});
  QCOMPARE(mLong.size(),1);
  const auto longBoxes=quickRedact::markBoxes(longOne,mLong.first(),QRect(0,0,800,120));
  QCOMPARE(longBoxes.size(),1);
  QVERIFY(longBoxes.first().mark.left()>280);
  QVERIFY(longBoxes.first().mark.right()>=longOne.first().rect.right());

  // Middle parameter: both the prefix and trailing ordinary parameter stay uncovered.
  const QString midUrl="https://meet.northwind.example/j/84920173645?from=cal&pwd="+p1+"&uname=Alice";
  const QList<RecognizedWord> midOne{{midUrl,QRect(20,40,656,16),95,0}};
  const auto mMid=quickRedact::find(midOne,QStringList{"key"});
  QCOMPARE(mMid.size(),1);
  const auto midBoxes=quickRedact::markBoxes(midOne,mMid.first(),QRect(0,0,800,120));
  QCOMPARE(midBoxes.size(),1);
  QVERIFY(midBoxes.first().mark.left()>380);
  QVERIFY(midBoxes.first().mark.right()<midOne.first().rect.right()-50);

  // Two password parameters in one URL produce two separate marks.
  const QString twoUrl="https://meet.northwind.example/j/84920173645?pwd="+p1+"&passcode=482913";
  const QList<RecognizedWord> twoOne{{twoUrl,QRect(20,40,616,16),95,0}};
  const auto mTwo=quickRedact::find(twoOne,QStringList{"key"});
  QCOMPARE(mTwo.size(),1);
  QCOMPARE(quickRedact::markBoxes(twoOne,mTwo.first(),QRect(0,0,800,120)).size(),2);

  // 2. Wrapped meeting links (the exact #3779 failure modes): line 1 host/path stays untouched.
  QCOMPARE(found(words("https://meet.northwind.example/j/84920173645? | pwd="+p1),all),
           QStringList{"key: pwd="+p1});
  QCOMPARE(found(words("https://meet.acme-labs.example/j/92847163520? | pwd="+p2),all),
           QStringList{"key: pwd="+p2});
  QCOMPARE(found(words("https://meet.northwind.example/j/84920173645 | ?pwd="+p1),all),
           QStringList{"key: ?pwd="+p1});
  QCOMPARE(found(words("https://meet.northwind.example/j/84920173645?from=cal& | pwd="+p1),all),
           QStringList{"key: pwd="+p1});
  QCOMPARE(found(words("https://meet.northwind.example/j/84920173645?pwd= | "+p1),all),
           QStringList{"key: "+p1});
  QCOMPARE(found(words("https://meet.northwind.example/j/84920173645?pass | code=482913"),all),
           QStringList{"key: code=482913"});
  // 3-line wrap and underlined-link OCR slips ("/" read as "l", "?" read as "7" or "?2").
  QCOMPARE(found(words("https://meet.northwind.examplel | j/84920173645? | pwd="+p1),all),
           QStringList{"key: pwd="+p1});
  QCOMPARE(found(words("https://meet.acme-labs.examplel | j/928471635207pwd= | "+p3),all),
           QStringList{"key: "+p3});
  QCOMPARE(found(words("https://meet.acme-labs.example/j/51928374650 | ?2password="+p4),all),
           QStringList{"key: ?2password="+p4});
  QCOMPARE(found(words("https://meet.northwind.example/j/84920173645?pwd="+p1.left(6)+" | "+p1.mid(6)),all),
           QStringList{"key: https://meet.northwind.example/j/84920173645?pwd="+p1.left(6)+" "+p1.mid(6)});
  {const auto wrappedMid=words("https://meet.northwind.example/j/84920173645?pwd="+p1.left(6)+" | "+p1.mid(6));
   const auto mm=quickRedact::find(wrappedMid,all);
   QCOMPARE(mm.size(),1);
   const auto boxes=quickRedact::markBoxes(wrappedMid,mm.first(),QRect(0,0,800,200));
   QCOMPARE(boxes.size(),2);
   // Line 1 mark covers only the partial passcode tail, leaving host/path readable.
   QVERIFY(boxes.at(0).mark.left()>wrappedMid.at(0).rect.left()+250);
   // Line 2 mark covers the whole wrapped remainder.
   QVERIFY(boxes.at(1).mark.left()<=wrappedMid.at(1).rect.left());
   QVERIFY(boxes.at(1).mark.right()>=wrappedMid.at(1).rect.right());}

  // Wrapped link inside a narrow calendar card beside a sidebar column.
  const QList<RecognizedWord> calCard{
   {"10:00",QRect(20,20,40,16),95,0},
   {"https://meet.northwind.example/j/84920173645?",QRect(160,20,360,16),95,0},
   {"Room",QRect(620,20,32,16),95,0},
   {"Sync",QRect(20,44,32,16),95,1},
   {"pwd="+p1,QRect(160,44,128,16),95,1},
   {"Confirmed",QRect(620,44,72,16),95,1},
  };
  QCOMPARE(found(calCard,all),QStringList{"key: pwd="+p1});

  // 3. Labelled "Passcode: 482913" lines next to meeting invites (inline, with separator, and stacked).
  QCOMPARE(found(words("Meeting ID: 849 2017 3645 | Passcode: 482913"),QStringList{"key"}),
           QStringList{"key: 482913"});
  QCOMPARE(found(words("Meeting Passcode: 482913"),QStringList{"key"}),
           QStringList{"key: 482913"});
  QCOMPARE(found(words("Passcode: 482913 · Host: Alice"),QStringList{"key"}),
           QStringList{"key: 482913"});
  const QList<RecognizedWord> pipeInline{
   {"Passcode:",QRect(20,20,72,16),95,0},
   {"482913",QRect(100,20,48,16),95,0},
   {"|",QRect(156,20,8,16),95,0},
   {"Host:",QRect(172,20,40,16),95,0},
   {"Alice",QRect(220,20,40,16),95,0},
  };
  QCOMPARE(found(pipeInline,QStringList{"key"}),QStringList{"key: 482913"});
  QCOMPARE(found(words("Passcode: 482913 (required)"),QStringList{"key"}),
           QStringList{"key: 482913"});
  QCOMPARE(found(words("Passcode | 482913"),QStringList{"key"}),
           QStringList{"key: 482913"});

  // 4. Negative guards: Unix PWD paths, ordinary links, placeholders, and invite prose stay visible.
  QCOMPARE(found(words("PWD=/home/lab | OLDPWD=/var/tmp | pwd=/home/alice/work"),all),QStringList{});
  QCOMPARE(found(words("https://docs.example.com/guide | PWD=/home/alice/project"),all),QStringList{});
  QCOMPARE(found(words("https://example.com/shell?pwd=/home/alice/work"),all),QStringList{});
  QCOMPARE(found(words("https://example.com/shell?pwd=%2Fhome%2Falice"),all),QStringList{});
  QCOMPARE(found(words("https://example.com/blog?p=123456&page=2&pw=1200"),all),QStringList{});
  QCOMPARE(found(words("https://meet.northwind.example/j/84920173645?pwd=true&passcode=none&password=changeme"),all),QStringList{});
  QCOMPARE(found(words("https://meet.northwind.example/j/84920173645?pwd=****"),all),QStringList{});
  QCOMPARE(found(words("passcode_required: true | passcode_length: 6"),all),QStringList{});
  QCOMPARE(found(words(zoom+" | Agenda | Notes"),all),QStringList{"key: "+zoom});
  // S4: non-passcode PIN label before a parenthesized note stays visible.
  QCOMPARE(found(words("PIN: 2024 (year)"),QStringList{"key"}),QStringList{});

  // 5. S1/S2 regressions:
  // a) S1: a URL holding both a password parameter and another selected category (IP, email, name, list)
  // promotes the word to whole-word coverage so the other secret is never left readable.
  {const QString ipUrl="http://192.168.1.1/login?password="+p1;
   const QList<RecognizedWord> w{{ipUrl,QRect(20,40,360,16),95,0}};
   const auto m=quickRedact::find(w,QStringList{"key","ip"});
   QCOMPARE(m.size(),1);
   QVERIFY(m.first().spans.isEmpty());
   QVERIFY(quickRedact::markBoxes(w,m.first(),QRect(0,0,500,120)).first().mark.left()<=20);}
  {const QString emailUrl="https://meet.example/j/123?pwd="+p1+"&email=alice@example.com";
   const QList<RecognizedWord> w{{emailUrl,QRect(20,40,480,16),95,0}};
   const auto m=quickRedact::find(w,QStringList{"key","email"});
   QCOMPARE(m.size(),1);
   QVERIFY(m.first().spans.isEmpty());
   QVERIFY(quickRedact::markBoxes(w,m.first(),QRect(0,0,600,120)).first().mark.left()<=20);}
  {const QString nameUrl="https://zoom.example/j/123?pwd="+p1+"&uname=Alice";
   const QList<RecognizedWord> w{{nameUrl,QRect(20,40,400,16),95,0},{"Smith",QRect(428,40,40,16),95,0}};
   const auto res=quickRedact::find(w,QStringList{"key","name"},quickRedact::Sources{"","Alice Smith",{},{}},2000);
   QCOMPARE(res.matches.size(),2);
   QCOMPARE(res.matches.at(0).category,QStringLiteral("key"));
   QVERIFY(res.matches.at(0).spans.isEmpty());
   QCOMPARE(res.matches.at(1).category,QStringLiteral("name"));
   QCOMPARE(res.matches.at(1).words,QList<int>{1});}
  {const QString listUrl="https://zoom.example/j/123?pwd="+p1+"&org=Northwind";
   const QList<RecognizedWord> w{{listUrl,QRect(20,40,420,16),95,0}};
   const auto res=quickRedact::find(w,QStringList{"key","list"},quickRedact::Sources{"","",{"Northwind"},{}},2000);
   QCOMPARE(res.matches.size(),1);
   QVERIFY(res.matches.at(0).spans.isEmpty());}
  // A numeric passcode that also looks like a phone stays narrow (only the passcode is covered).
  {const QString numUrl="https://meet.northwind.example/j/84920173645?passcode=2025550148";
   const QList<RecognizedWord> w{{numUrl,QRect(20,40,520,16),95,0}};
   const auto m=quickRedact::find(w,QStringList{"key","phone"});
   QCOMPARE(m.size(),1);
   QVERIFY(!m.first().spans.isEmpty());
   QVERIFY(quickRedact::markBoxes(w,m.first(),QRect(0,0,700,120)).first().mark.left()>350);}
  // b) S2: parameters structuralMatches() already covered on nightly stay covered even when
  // urlPasswordValue() declines them (?pass=sunshine, ?pin=abcd, ?pass=sunshine&pwd=...).
  QCOMPARE(found(words("https://example.com/login?pass=sunshine"),QStringList{"key"}),
           QStringList{"key: https://example.com/login?pass=sunshine"});
  QCOMPARE(found(words("https://example.com/login?pin=abcd"),QStringList{"key"}),
           QStringList{"key: https://example.com/login?pin=abcd"});
  {const QString both="https://example.com/login?pass=sunshine&pwd="+p1;
   const QList<RecognizedWord> w{{both,QRect(20,40,440,16),95,0}};
   const auto m=quickRedact::find(w,QStringList{"key"});
   QCOMPARE(m.size(),1);
   // Structural covers the word whole because pass=sunshine was not covered by a sub-word span.
   QVERIFY(m.first().spans.isEmpty());}
 }
 // #3780: labelled license, licence, product and activation keys are covered whole inline, in
 // settings-page row layouts, and stacked, under both Keys and tokens and All of these, while
 // ordinary prose, placeholders, tables with a Key column, and software license text stay visible.
 void labelledLicenseKeys() {
  const QString k1=QStringList{"ACME","9R4T2","7W5K8","3M6N1","8P2V5"}.join('-');
  const QString k2=QStringList{"NWPRO","8K4M9","7P2Q6","5R3T8","9V1W4"}.join('-');
  const QString k3=QStringList{"ACTV","4H7J2","9K3L6","8M5N1","2P4Q7"}.join('-');
  const auto placed=[](const QList<QPair<QString,int>>& row,int line){
   QList<RecognizedWord> out;
   for(const auto& [text,x]:row)out.append({text,QRect(x,line*40,int(text.size())*8,20),90,line});
   return out;
  };
  // 1. Same line with colon (Keys and tokens and All of these).
  for(const QStringList& cats:{QStringList{"key"},all}){
   QCOMPARE(found(words("Product License Key: "+k1),cats),QStringList{"key: "+k1});
   QCOMPARE(found(words("License Key: "+k1),cats),QStringList{"key: "+k1});
   QCOMPARE(found(words("Licence Key: "+k1),cats),QStringList{"key: "+k1});
   QCOMPARE(found(words("Product Key: "+k2),cats),QStringList{"key: "+k2});
   QCOMPARE(found(words("Activation Key: "+k3),cats),QStringList{"key: "+k3});
   QCOMPARE(found(words("Product License Key: "+k1+" (Active)"),cats),QStringList{"key: "+k1});
   // Settings-page row layout (no colon, value in right column).
   QCOMPARE(found(placed({{"Product",24},{"License",88},{"Key",152},{k2,320}},0),cats),QStringList{"key: "+k2});
   QCOMPARE(found(placed({{"Licence",24},{"Key",88},{k1,320}},0),cats),QStringList{"key: "+k1});
   QCOMPARE(found(placed({{"Product",24},{"Key",88},{k2,320}},0),cats),QStringList{"key: "+k2});
   QCOMPARE(found(placed({{"Activation",24},{"Key",112},{k3,320}},0),cats),QStringList{"key: "+k3});
  }
  // Env/config assignments, stacked layout, and hyphen-wrapped key.
  for(const auto& [var,val]:{std::pair{"LICENSE_KEY",k1},{"PRODUCT_KEY",k2},{"ACTIVATION_KEY",k3}}){
   const QString pair=QString(var)+'='+val;
   QCOMPARE(found(words(pair),QStringList{"key"}),QStringList{"key: "+pair});
  }
  QCOMPARE(found(placed({{"Product",28},{"License",92},{"Key",156}},0)+placed({{k1,28}},1),QStringList{"key"}),QStringList{"key: "+k1});
  QCOMPARE(found(words("Product License Key: "+k1.left(11)+" | "+k1.mid(11)),all),QStringList{"key: "+k1.left(11)+" "+k1.mid(11)});
  // 2. Ordinary pages stay untouched under both Keys and tokens and All of these.
  for(const QStringList& cats:{QStringList{"key"},all}){
   QCOMPARE(found(words("Product key features"),cats),QStringList{});
   QCOMPARE(found(words("Product key features: Offline"),cats),QStringList{});
   QCOMPARE(found(placed({{"Product",24},{"key",88},{"features",120}},0)+placed({{"256-bit",24},{"AES",88}},1),cats),QStringList{});
   QCOMPARE(found(words("License key: not set"),cats),QStringList{});
   QCOMPARE(found(words("License key: not-set"),cats),QStringList{});
   QCOMPARE(found(words("License key: unset"),cats),QStringList{});
   QCOMPARE(found(placed({{"License",24},{"key:",88},{"not",128},{"set",154}},0),cats),QStringList{});
   QCOMPARE(found(placed({{"License",24},{"Key",88},{"Not",320},{"set",352}},0),cats),QStringList{});
   QCOMPARE(found(words("Activation key required"),cats),QStringList{});
   QCOMPARE(found(words("Activation key: required"),cats),QStringList{});
   QCOMPARE(found(words("Activation key required: yes"),cats),QStringList{});
   QCOMPARE(found(placed({{"Activation",24},{"key",112},{"required",144}},0)+placed({{"Step",24},{"1",64}},1),cats),QStringList{});
   // Product table with a Key column.
   const auto table=placed({{"Product",24},{"Key",220},{"Price",380}},0)
    +placed({{"Widget",24},{"WDG-1042",220},{"$19",380}},1)
    +placed({{"Router",24},{"RTR-9034",220},{"$89",380}},2);
   QCOMPARE(found(table,cats),QStringList{});
   const auto twoCol=placed({{"Product",24},{"Key",220}},0)
    +placed({{"Widget",24},{"WDG-1042",220}},1)
    +placed({{"Router",24},{"RTR-9034",220}},2);
   QCOMPARE(found(twoCol,cats),QStringList{});
   // Software license text and placeholders.
   QCOMPARE(found(words("MIT License | Permission is hereby granted, free of charge, to any person obtaining a copy"),cats),QStringList{});
   QCOMPARE(found(words("License: Apache-2.0 | SPDX-License-Identifier: MIT"),cats),QStringList{});
   QCOMPARE(found(words("Without a valid license key, the software runs in evaluation mode. | You may not share your product key or activation key with third parties."),cats),QStringList{});
   QCOMPARE(found(words("Section 4. License Key: You are granted a non-exclusive license to use this software."),cats),QStringList{});
   QCOMPARE(found(words("License key: your-license-key-here | Product key: sample-product-key"),cats),QStringList{});
  }
 }
};
QTEST_APPLESS_MAIN(QuickRedactTest)
#include "test_quick_redact.moc"
