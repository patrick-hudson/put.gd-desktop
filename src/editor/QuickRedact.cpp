#include <climits>
#include "QuickRedact.h"
#include <QElapsedTimer>
#include <QChar>
#include <QDate>
#include <QHash>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QPair>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <array>
#include <functional>
#include <cmath>
#include <iterator>
#include <numeric>
#include <optional>
#include "putgd/strings/editor.h"

namespace putgd::editor::quickRedact {
namespace {
// A word as matching sees it: NFKC, with every Unicode decimal digit as ASCII.
QString normalized(const QString& word) {
 auto text=word.normalized(QString::NormalizationForm_KC);
 for(auto& c:text)if(c.category()==QChar::Number_DecimalDigit&&c.unicode()>'9')c=QChar('0'+c.digitValue());
 return text;
}
bool hasDigit(const QString& text) {return std::any_of(text.cbegin(),text.cend(),[](QChar c){return c>='0'&&c<='9';});}
// Inside a number the shape fixes the alphabet to digits: O, l, I, S and B
// read as 0, 1, 1, 5 and 8 in a word that has a digit and no other letter, and
// @ as 0 between two digits or a digit and a dot (198.51.10@.223, #1913).
// The phone rule's view (ids) keeps an ID's letter prefix as letters (#2085, below); a phone's group
// before the word on its line (afterGroup) says its letters are misread digits after all, and the next
// word when recognition split the ID there (next: B6 73-4266) is read on with it.
QString digitView(const QString& original,bool ids=false,bool afterGroup=false,const QString& next={}) {
 static const QHash<QChar,QChar> confused{{'O','0'},{'l','1'},{'I','1'},{'i','1'},{'S','5'},{'B','8'}};
 if(!hasDigit(original))return original;
 // #1820: between two digits, recognition reads a printed hyphen as a hyphen-like dash or a minus sign
 // (4111–1111–1111–1111). An em dash, or a dash beside anything else, stays as read.
 QString word=original;
 for(qsizetype i=1;i+1<word.size();++i){const auto c=word.at(i).unicode();if((c==0x2010||c==0x2011||c==0x2012||c==0x2013||c==0x2212)&&word.at(i-1).isDigit()&&word.at(i+1).isDigit())word[i]=QChar('-');}
 for(const auto c:word)if(c.isLetter()&&!confused.contains(c))return word;
 QString out=word;
 // #2085: for the phone rule, letters that open the word are an ID's prefix, not misread digits: the
 // order number SO-202690544 and the SKU B673-4266 read as 50-202690544 and 8673-4266, both phones.
 // Such a run of letters stays letters when it holds an S or a B and is two letters or more, or is
 // joined to the number by a hyphen within five characters and no phone group comes before the word
 // (Tel 555 S12-3456 stays a phone). A run of O, l and I alone is still a misread 0 or 1
 // (O20 7946 0958, l-800-555-0199, OO1 23 45), and so is an S or B among a phone's spaced groups
 // (555 S1B 4567). The run opens the word after any punctuation but a dialling form's "+", or follows a
 // character no number is written with: a row number and a cell border before it (13_|SO-202657843).
 // Cards and addresses keep the plain digit view (S555-5555-5555-4444, SB.51.100.7).
 qsizetype p=ids?0:word.size();while(p<word.size()&&!word.at(p).isLetterOrNumber()&&word.at(p)!='+')++p;
 if(p<word.size()&&!word.at(p).isLetter()){p=0;while(p<word.size()&&!(word.at(p).isLetter()&&p>0&&!word.at(p-1).isDigit()&&!QStringLiteral("+-.()/ ").contains(word.at(p-1))))++p;}
 qsizetype q=p;while(q<word.size()&&word.at(q).isLetter())++q;
 {static const QRegularExpression joined(QStringLiteral("^[0-9OlIiSB]{0,4}-\\d"));
  const auto run=QStringView(word).mid(p,q-p);
  const bool prefix=(run.contains(u'S')||run.contains(u'B'))&&(run.size()>=2||(!afterGroup&&joined.match(word.mid(q)+next).hasMatch()));
  if(!prefix)q=p;}
 for(qsizetype i=0;i<out.size();++i)if(i<p||i>=q)out[i]=confused.value(out.at(i),out.at(i));
 for(qsizetype i=1;i+1<out.size();++i)if(out.at(i)=='@'&&(out.at(i-1).isDigit()||out.at(i-1)=='.')&&(out.at(i+1).isDigit()||out.at(i+1)=='.'))out[i]='0';
 return out;
}
// Inside an IPv6 address the alphabet is hex: O, l, I, i and S read as 0, 1, 1, 1 and 5, and @ as 0
// (fe8@::…, fe80::4fic:…; #1913).
QString hexView(const QString& word) {
 static const QHash<QChar,QChar> confused{{'O','0'},{'l','1'},{'I','1'},{'i','1'},{'S','5'},{'@','0'}};
 if(!word.contains(':'))return word;
 for(const auto c:word)if(c.isLetter()&&!confused.contains(c)&&!QStringLiteral("abcdefABCDEF").contains(c))return word;
 QString out=word;for(auto& c:out)c=confused.value(c,c);
 // ...and only where every group stays a group of four or fewer: "alice@2001:db8::1" is a name, then
 // an address (Sol on #1916).
 {static const QRegularExpression groups(QStringLiteral("[^:\\[\\]/]{5,}"));
  // Inside its brackets when it has them ("[2001:db8::AB0D]:54321": the port is no group).
  auto head=out.left(out.indexOf('/')<0?out.size():out.indexOf('/'));
  if(head.contains(']'))head=head.left(head.indexOf(']'));
  if(groups.match(head).hasMatch())return word;}
 // A colon of "::" is read as a dash or a dot beside the other one; a stray
 // one beside a whole "::" is dropped rather than making ":::".
 for(qsizetype i=0;i<out.size();++i)if((out[i]=='-'||out[i]=='.')&&((i>0&&out[i-1]==':')||(i+1<out.size()&&out[i+1]==':'))){
  const bool tripled=(i>1&&out[i-1]==':'&&out[i-2]==':')||(i+2<out.size()&&out[i+1]==':'&&out[i+2]==':')||(i>0&&i+1<out.size()&&out[i-1]==':'&&out[i+1]==':');
  if(tripled){out.remove(i,1);--i;}else out[i]=':';
 }
 return out;
}
// An email whose last dot was lost: the word with "@" and no dot after it,
// followed on its line by a word of letters, reads as one address.
// #1930: only a word close beside it (a gap no wider than the line is tall)
// and only from a word wide enough to hold an address. Read off a bar chart,
// "s@525" and "ia" 648 px apart on one row were taken for s@525.ia; a chart
// legend's square colour swatch read as "W@W" (a 25 x 25 box) before its label
// "Egress" for W@W.Egress. Even "i@i" is 1.3 times as wide as it is tall (13 x 10
// at 10 px).
// #2954: the last dot of an address in small type can be lost inside the word ("petra@mailexample"). A word that is
// name@word gets one back when it ends in a domain ending that ends few other words, or, with a shorter ending, when it
// stands in a column with two whole addresses or more. A shell prompt (mei@laptop:~$, [mei@laptop ~]$, mei@laptop ~ %)
// is not one, and neither are git@..., name@version and other name@word, which stay as read.
// The endings of systemd units and image files, which are no domain endings (user@1000.service, logo@2x.png).
QString fileEnding() {return QStringLiteral("(?i:service|socket|mount|automount|timer|slice|scope|device|swap|path|png|jpe?g|gif|svg|webp|ico|bmp|tiff?|avif|heic)");}
// Whether word i is a whole address, not a systemd unit or an image file (as in the email rule).
bool wholeAddress(const QString& word) {
 static const QRegularExpression whole(QStringLiteral("^[(<\"'\\x{201c}]?(?:[_|\\x{2014}]*[|\\x{2014}])?_{0,2}(?:mailto:)?[\\p{L}\\p{N}][\\p{L}\\p{M}\\p{N}._%+-]*@[A-Za-z0-9-]+(?:\\.[A-Za-z0-9-]+)*\\.(?!")+fileEnding()+QStringLiteral("(?![\\w-]))[A-Za-z]{2,}[.,;)>\"'\\x{201d}]*$"));
 return word.contains('@')&&whole.match(word).hasMatch();
}
// Whether the word after name@host shows a shell prompt: a path or a colon beside it, or the prompt's own sign as
// a word at most three words on ("mei@laptop docs %"). A price or a number in the next column does not.
bool promptAfter(const QList<QString>& plain,const QList<RecognizedWord>& candidates,qsizetype i) {
 static const QRegularExpression path(QStringLiteral("^[~:/]")),sign(QStringLiteral("^[%$#>\\x{276f}\\x{279c}]+$"));
 for(qsizetype k=i+1;k<plain.size()&&k<=i+3;++k){
  const auto& before=candidates.at(k-1).rect;const auto& here=candidates.at(k).rect;
  const auto apart=here.left()-before.right(),height=qMax(before.height(),here.height());
  if(candidates.at(k).line!=candidates.at(i).line)return false;
  // Some prompts set the path off with two spaces.
  if(k==i+1&&apart<=2*height&&path.match(plain.at(k)).hasMatch())return true;
  if(apart>height)return false;
  if(sign.match(plain.at(k)).hasMatch())return true;
 }
 return false;
}
// The domain's lost dot in word i, or -1. whole: the page's whole addresses, in reading order.
qsizetype lostDot(const QList<QString>& plain,const QList<RecognizedWord>& candidates,qsizetype i,const QList<qsizetype>& whole) {
 static const QRegularExpression word(QStringLiteral("^[(<\"'\\x{201c}]?(?:[_|\\x{2014}]*[|\\x{2014}])?_{0,2}(?:mailto:)?([\\p{L}\\p{N}][\\p{L}\\p{M}\\p{N}._%+-]*)@([A-Za-z][A-Za-z0-9-]*[A-Za-z])[.,;)>\"'\\x{201d}]*$"),QRegularExpression::CaseInsensitiveOption),
  ending(QStringLiteral("^(?!telecom$|intercom$).{3,}?(com|org|edu|gov|couk|example|invalid)$"),QRegularExpression::CaseInsensitiveOption),
  brief(QStringLiteral("^(?!.*(?:la|con|pro|unit)test$).{3,}?(?<!-)(net|test|info|dev|app|de|uk|eu|io|co|fr|nl|es|it|pl|se|ch|at|be|ca|au|us)$"),QRegularExpression::CaseInsensitiveOption);
 const auto found=word.match(plain.at(i));if(!found.hasMatch()||found.captured(1)==QLatin1String("git"))return -1;
 const auto domain=found.captured(2);
 auto end=ending.match(domain);
 const bool sure=end.hasMatch()||(found.captured(1).contains('.')&&domain.size()>5&&domain.endsWith(QLatin1String("net"),Qt::CaseInsensitive));
 if(!end.hasMatch())end=brief.match(domain);
 if(!end.hasMatch()||promptAfter(plain,candidates,i))return -1;
 if(!sure){
  // Two whole addresses in its column, at most three rows of a loose list away.
  const auto& here=candidates.at(i).rect;int column=0;
  const auto counts=[&](qsizetype k){column+=std::abs(candidates.at(k).rect.left()-here.left())<=here.height()/2;};
  const auto near=[&](qsizetype k){return std::abs(candidates.at(k).rect.top()-here.top())<=7*here.height();};
  const auto at=std::lower_bound(whole.cbegin(),whole.cend(),i);
  for(auto k=at;column<2&&k!=whole.cend()&&near(*k);++k)counts(*k);
  for(auto k=at;column<2&&k!=whole.cbegin()&&near(*(k-1));--k)counts(*(k-1));
  if(column<2)return -1;
 }
 return found.capturedStart(2)+end.capturedStart(1);
}
// #3001: a line drawn under the text, such as a spelling line, turns a domain's dot into a comma ("ada@mail,example"). One
// before a known ending at the end of the word is read as the dot. Returns the word with its dots, or nothing.
QString commaAsDot(const QString& word) {
 static const QRegularExpression shape(QStringLiteral("^([^@]+@[A-Za-z0-9-]+(?:[.,\\x{ff0c}\\x{3001}][A-Za-z0-9-]+)*)[,\\x{ff0c}\\x{3001}]((?:com|net|org|edu|gov|example|invalid)[.,;)>\"'\\x{201d}]*)$"),QRegularExpression::CaseInsensitiveOption),
  comma(QStringLiteral("[,\\x{ff0c}\\x{3001}]"));
 const auto found=shape.match(word);if(!found.hasMatch())return {};
 auto before=found.captured(1);const auto at=before.indexOf('@');
 auto domain=before.mid(at);domain.replace(comma,QStringLiteral("."));
 before=before.left(at)+domain+'.'+found.captured(2);
 return wholeAddress(before)?before:QString();
}
// How many letters to change, add or drop to turn one text into the other.
int editDistance(const QString& a,const QString& b) {
 QList<int> row(b.size()+1);std::iota(row.begin(),row.end(),0);
 for(qsizetype i=1;i<=a.size();++i){
  int corner=row.at(0);row[0]=int(i);
  for(qsizetype j=1;j<=b.size();++j){const int above=row.at(j);row[j]=std::min({above+1,row.at(j-1)+1,corner+(a.at(i-1)==b.at(j-1)?0:1)});corner=above;}
 }
 return row.last();
}
// #3181: the number of the cell before it read as part of an address ("268emil@larkmail.test"). How far into the word the
// address then starts, by the word's average letter: within half a line height for 98 in 100 of 789 such words. 0 without a number.
int numberWidth(const RecognizedWord& word) {
 int digits=0;while(digits<word.text.size()&&word.text.at(digits).isDigit())++digits;
 return digits<1||digits>6||digits>=word.text.size()||!word.text.at(digits).isLetter()?0:int(word.rect.width()*digits/word.text.size());
}
// Whether at most one letter changed, added or dropped turns one text into the other.
bool oneLetterOff(const QString& a,const QString& b) {
 const auto most=qMin(a.size(),b.size());qsizetype front=0,back=0;
 while(front<most&&a.at(front)==b.at(front))++front;
 while(back<most-front&&a.at(a.size()-1-back)==b.at(b.size()-1-back))++back;
 return qMax(a.size(),b.size())-front-back<=1;
}
// The lines that a mail header's message identifiers stand on (#1942), each with the word that starts it.
QHash<int,int> identifierLines(const QList<RecognizedWord>& candidates) {
 // The header's field name, colon and all, starts the line; the word in prose does not count.
 static const QRegularExpression header(QStringLiteral("^(?:Message-ID|In-Reply-To|References|X-Message-ID|Resent-Message-ID):$"),QRegularExpression::CaseInsensitiveOption);
 QHash<int,std::pair<int,int>> starts;
 for(int w=0;w<candidates.size();++w){
  auto at=starts.find(candidates.at(w).line);if(at==starts.end()){starts.insert(candidates.at(w).line,{w,-1});continue;}
  const int left=candidates.at(w).rect.left();
  if(left<candidates.at(at->first).rect.left())*at={w,at->first};
  else if(at->second<0||left<candidates.at(at->second).rect.left())at->second=w;
 }
 QHash<int,int> out;
 for(auto at=starts.cbegin();at!=starts.cend();++at){
  // Recognition may give the colon as a word of its own ("References" ":"), Sol on #1956.
  const auto& field=candidates.at(at->first).text;const bool apart=at->second>=0&&candidates.at(at->second).text==QLatin1String(":");
  if(header.match(field).hasMatch()||(apart&&header.match(field+QLatin1Char(':')).hasMatch()))out.insert(at.key(),at->first);
 }
 return out;
}
// #3220: PaddleOCR reads the dot and the "i" of an ending as "j" or "ji" ("ada@mailjnvalid", "ada@mossmailjit"). Gives them back.
// Few words end that way (dojo, mojo, banjo).
QString dottedI(QString domain) {
 static const QRegularExpression joined(QStringLiteral("(?<=[\\p{L}\\p{N}])[.,]?ji?(?=(?:nvalid|nfo|t|(?<!doj|moj|anj)o)$)"));
 return domain.replace(joined,QStringLiteral(".i"));
}
// #3220: the last dot of a domain is often lost, on every row alike ("hugo74@windmerefr"), so no address of the column was read
// whole. Rows at one left edge count as addresses when three different names or more stand at nearly the same domain (one
// letter in four may differ) and that domain shows its ending: after a dot or a comma ("leif@windmere,fr") where three names
// have nearly that row's domain, or in half of the rows as a longer one (net, test). Three names at different domains count
// when all end in the same longer ending. The domain has eight letters or more. A host (mei@laptop, mei@intranet,
// mei@build-test) shows no ending, and one with another number of hyphens (mei@windmere-nas) is not nearly the same domain.
QList<QList<int>> domainColumns(const QList<QString>& plain,const QList<RecognizedWord>& candidates,const QHash<int,int>& identifiers,bool spellingLinesOut) {
 static const QRegularExpression word(QStringLiteral("^[(<\"'\\x{201c}]?[_|\\x{2014}]*(?:mailto:)?([\\p{L}\\p{N}][\\p{L}\\p{M}\\p{N}._%+,-]*)@([\\p{L}\\p{N}.,\\x{ff0c}\\x{3001}-]+)[.,;)>\"'\\x{201d}]*$")),
  known(QStringLiteral("[\\p{L}\\p{N}][.,\\x{ff0c}\\x{3001}]+(com|net|org|edu|gov|example|invalid|test|info|dev|app|de|uk|eu|io|co|fr|nl|es|it|pl|se|ch|at|be|ca|au|us)$")),
  bare(QStringLiteral("^(?!(?:.*\\W)?(?:inter|intra|extra|ether|sub|bot|pla|cabi|mag)net$|(?:.*\\W)?(?:tele|inter)com$|.*(?:la|con|pro|unit)test$).{4,}(?<!-)(com|net|org|edu|gov|example|invalid|test|info)$")),
  letter(QStringLiteral("\\p{L}")),other(QStringLiteral("[^\\p{L}-]")),comma(QStringLiteral("[,\\x{ff0c}\\x{3001}]"));
 using Names=QSet<QString>;
 struct Group {QList<int> rows;QHash<QString,Names> domains;QHash<QString,int> marks;QHash<QString,QString> marked;QStringList recent;Names names;int ended=0,dots=0;};
 // recent: the last different domains (of a group, those with an ending), so a long column of them stays quick. ended: the names per longer ending.
 struct Edge {int left;QList<Group> groups;QHash<QString,int> group;QStringList recent;QHash<QString,Names> ended;};
 QList<Edge> edges;QHash<int,QString> endings,unmarked;QList<QList<int>> found;
 for(int i=0;i<plain.size();++i){
  if(!plain.at(i).contains('@')||identifiers.contains(candidates.at(i).line))continue;
  const auto parts=word.match(plain.at(i));
  if(!parts.hasMatch()||!parts.captured(1).contains(letter)||parts.captured(1)==QLatin1String("git")||promptAfter(plain,candidates,i))continue;
  auto read=parts.captured(2).toLower();while(!read.isEmpty()&&!read.back().isLetterOrNumber())read.chop(1);
  read=dottedI(read);
  auto domain=read;domain.remove(other);if(domain.size()<8||domain.size()>64)continue;
  const auto name=parts.captured(1).toLower(),mark=known.match(read).captured(1),ending=bare.match(read).captured(1);
  const auto& box=candidates.at(i).rect;
  auto edge=std::find_if(edges.begin(),edges.end(),[&](const Edge& e){return std::abs(e.left-box.left())<=box.height()/2;});
  if(edge==edges.end())edge=edges.insert(edges.end(),{box.left(),{},{},{},{}});
  int group=edge->group.value(domain,-1);
  if(group<0){
   for(const auto& d:std::as_const(edge->recent))if(std::abs(d.size()-domain.size())<=3&&d.count('-')==domain.count('-')&&editDistance(d,domain)<=qMin(d.size(),domain.size())/4){group=edge->group.value(d);break;}
   if(group<0){group=int(edge->groups.size());edge->groups.append(Group{});}
   edge->group.insert(domain,group);edge->recent.append(domain);if(edge->recent.size()>64)edge->recent.removeFirst();
  }
  auto& into=edge->groups[group];into.rows.append(i);into.names.insert(name);into.domains[domain].insert(name);
  if(!mark.isEmpty()){
   ++into.dots;++into.marks[mark];if(!into.marked.contains(domain))into.recent.append(domain);into.marked.insert(domain,mark);
   if(into.recent.size()>64)into.marked.remove(into.recent.takeFirst());
  }else{if(read.contains(comma))++into.dots;else if(!read.contains('.'))unmarked.insert(i,domain);}
  // After a comma an ending is the domain's own only where the rows agree on it (shown).
  if(!ending.isEmpty()){into.ended+=mark.isEmpty()||wholeAddress(plain.at(i));edge->ended[ending].insert(name);endings.insert(i,ending);}
 }
 // Most rows with such a dot or any comma have the same ending after it, and three names have nearly the whole domain of such a row.
 const auto shown=[](const Group& group){
  for(auto at=group.marked.cbegin();at!=group.marked.cend();++at){
   if(group.marks.value(at.value())*2<=group.dots)continue;
   Names close;for(auto there=group.domains.cbegin();there!=group.domains.cend()&&close.size()<3;++there)if(oneLetterOff(there.key(),at.key()))close+=there.value();
   if(close.size()>=3)return true;
  }
  return false;
 };
 // A login at the company's own host (mei@ironwell beside ironwell.fr) is nearer to the host than to the whole domain, and
 // has no letter more than it: one more is what is left of an ending ("rosa@windueret"). Not when the ending stands right
 // after it as a word of its own ("ada@ironwell fr"). Only where spelling lines were taken out: with one through the letters,
 // an address can lose its whole ending ("ingrid@windmere" of ingrid@windmere.fr) and look like such a login.
 const auto login=[&](const Group& group,int i){
  const auto domain=unmarked.value(i);if(!spellingLinesOut||domain.isEmpty()||group.marked.isEmpty())return false;
  if(i+1<plain.size()&&candidates.at(i+1).line==candidates.at(i).line&&candidates.at(i+1).rect.left()-candidates.at(i).rect.right()<=candidates.at(i).rect.height()&&group.marks.contains(QString(plain.at(i+1)).toLower().remove(other)))return false;
  int host=INT_MAX,full=INT_MAX;
  for(auto at=group.marked.cbegin();at!=group.marked.cend();++at){const auto name=at.key().chopped(at.value().size());if(domain.size()<=name.size())host=qMin(host,editDistance(domain,name));full=qMin(full,editDistance(domain,at.key()));}
  return host<full;
 };
 for(const auto& edge:std::as_const(edges))for(const auto& group:edge.groups){
  const bool all=group.names.size()>=3&&(group.ended*2>=group.rows.size()||shown(group));
  for(const int i:group.rows)if((all&&!login(group,i))||edge.ended.value(endings.value(i)).size()>=3)found.append(QList<int>{i});
 }
 return found;
}
// #3001: the same line makes the end of a domain unreadable ("ada@mailexauple"). A word name@word is taken for an address
// when it stands in a column with two whole addresses or more, at most three rows of a loose list away, and ends nearly as
// an address of that column ends (one letter in three may differ) or in a known ending after a dot or a comma. So a host
// (mei@laptop, mei@web-de), a mention or a version in such a column stays as read. The domain has eight letters or more,
// or a dot or comma before that ending ("ada@web,de"). An underscore read as a space may cut the name, so the column may also start at the
// word before it. email: the page as the email rule reads it.
QList<QList<int>> columnAddresses(const QList<QString>& plain,const QList<QString>& email,const QList<RecognizedWord>& candidates) {
 static const QRegularExpression word(QStringLiteral("^[(<\"'\\x{201c}]?[_|\\x{2014}]*(?:mailto:)?([\\p{L}\\p{N}][\\p{L}\\p{M}\\p{N}._%+,-]*)@([\\p{L}\\p{N}.,\\x{ff0c}\\x{3001}-]+)[.,;)>\"'\\x{201d}]*$")),
  last(QStringLiteral("\\.([A-Za-z]{2,})[.,;)>\"'\\x{201d}]*$")),known(QStringLiteral("[\\p{L}\\p{N}][.,\\x{ff0c}\\x{3001}]+(?:com|net|org|edu|gov|example|invalid|test|info|dev|app|de|uk|eu|io|co|fr|nl|es|it|pl|se|ch|at|be|ca|au|us)[.,;)>\"'\\x{201d}]*$"),QRegularExpression::CaseInsensitiveOption),letter(QStringLiteral("\\p{L}")),dot(QStringLiteral("[.,\\x{ff0c}\\x{3001}]")),other(QStringLiteral("[^\\p{L}\\p{N}]"));
 // Addresses read whole or with a comma for a dot, which keeps the word's length: a dot put back is a guess. A number read
 // together with the mention beside it (252@dalia.marlowe) is no address.
 static const QRegularExpression unit(QStringLiteral("\\.")+fileEnding()+QLatin1Char('$'));
 QList<int> whole;QStringList ends,domains;QList<QList<int>> found;
 const auto add=[&](int i,const QString& address){whole.append(i);ends.append(last.match(address).captured(1).toLower());auto domain=address.mid(address.indexOf('@')+1).toLower();while(!domain.back().isLetterOrNumber())domain.chop(1);domains.append(domain);};
 for(int i=0;i<email.size();++i)if(email.at(i).size()==plain.at(i).size()&&wholeAddress(email.at(i))&&email.at(i).left(email.at(i).indexOf('@')).contains(letter))add(i,email.at(i));
 // #3180: an address read as two or three words around its "@" ("ada @ mail,example"). Its gaps together are at most one and a
 // quarter of the page's ordinary spaces, where "lunch @ mail.example" has two, and 0.35 of the line's height (on a page without
 // ordinary words, 0.25). They may be half as wide again, still less than two spaces, when the name has a dot, a digit, a hyphen
 // or an underscore after a letter, as few words of a sentence have. A mention (ask @noor.hollis) has one real space and no address's ending.
 QList<double> spaces;
 for(int i=1;i<plain.size();++i){
  static const QRegularExpression ordinary(QStringLiteral("^\\p{L}{2,}$"));
  const auto& before=candidates.at(i-1);const auto& here=candidates.at(i);const int height=qMax(before.rect.height(),here.rect.height()),gap=here.rect.left()-before.rect.right()-1;
  if(before.line==here.line&&gap>0&&gap*10<=height*8&&ordinary.match(plain.at(i-1)).hasMatch()&&ordinary.match(plain.at(i)).hasMatch())spaces.append(double(gap)/height);
 }
 double widest=0.25;
 if(spaces.size()>=5){const auto middle=spaces.begin()+spaces.size()/2;std::nth_element(spaces.begin(),middle,spaces.end());widest=qMin(1.25**middle,0.35);}
 // pieces: a domain put together from more words than the text shows it has, which must be a domain of the column.
 struct Reading {QList<int> words;QString text;bool pieces=false;};
 QList<Reading> readings;
 for(int i=0;i<email.size();++i)if(email.at(i).contains('@')){
  // A word that is whole only with a dot put back (emil@rowanpor.ch) may be the first piece of a longer domain.
  const bool complete=wholeAddress(email.at(i));if(complete&&email.at(i).size()<=plain.at(i).size())continue;
  if(!complete)readings.append({{i},email.at(i)});
  // #2921: the domain read in pieces, a dot often as a space ("lena@almondshore example.org", "kai@canyonroad, invalid").
  Reading joined{{i},plain.at(i),true};
  for(int k=i+1;k<plain.size()&&k<=i+3&&candidates.at(k).line==candidates.at(i).line&&!plain.at(k).contains('@');++k){
   const auto& a=candidates.at(k-1).rect;const auto& b=candidates.at(k).rect;
   if(b.left()<=a.left()||(b.left()-a.right()-1)*10>7*qMax(a.height(),b.height()))break;
   joined.words.append(k);joined.text+=plain.at(k);readings.append(joined);
  }
 }
 for(int i=0;i<plain.size();++i){
  static const QRegularExpression border(QStringLiteral("^[^\\p{L}\\p{N}]+")),joined(QStringLiteral("\\p{L}[._\\d-]"));
  const auto& sign=plain.at(i);const int from=sign.startsWith('@')?i-1:i,to=sign.endsWith('@')?i+1:i;
  if(from==to||from<0||to>=plain.size()||candidates.at(from).line!=candidates.at(to).line)continue;
  int gaps=0,height=0;Reading reading;
  for(int k=from;k<=to;++k){const auto& box=candidates.at(k).rect;height=qMax(height,box.height());if(k>from)gaps+=qMax(0,box.left()-candidates.at(k-1).rect.right()-1);reading.words.append(k);reading.text+=plain.at(k);}
  // Without a cell's border read before the name ("|ada @").
  const auto name=reading.text.left(reading.text.indexOf('@')).remove(border);
  const double limit=joined.match(name).hasMatch()?widest*1.5:widest;
  if(reading.text.count('@')!=1||!name.contains(letter)||gaps>limit*height)continue;
  reading.text=name+reading.text.mid(reading.text.indexOf('@'));
  if(const auto dotted=commaAsDot(reading.text);!dotted.isEmpty())reading.text=dotted;
  // The domain's ending may stand apart as well ("ada @mail example"): one that an address on the page has. Its gap counts too.
  static const QRegularExpression unfinished(QStringLiteral("@[A-Za-z][A-Za-z0-9-]*([.,]?)$"));
  if(const auto open=unfinished.match(reading.text);to+1<plain.size()&&candidates.at(to+1).line==candidates.at(to).line&&open.hasMatch()&&ends.contains(plain.at(to+1).toLower())&&gaps+qMax(0,candidates.at(to+1).rect.left()-candidates.at(to).rect.right()-1)<=limit*height){
   reading.text.chop(open.capturedLength(1));reading.text+='.'+plain.at(to+1);reading.words.append(to+1);
  }
  if(wholeAddress(reading.text)&&known.match(reading.text).hasMatch())add(from,reading.text);
  readings.append(reading);
 }
 if(whole.size()<2)return found;
 // #3180: the "@" read as a letter or digit that looks like it ("corinQmail.example"), before the domain of a whole address at
 // the same left edge. The domain is looked for where it fits best, with at most one letter in six read wrong, so docs.mail.example
 // and www.mail.example stay as read, and so does www.email.example. At most 64 domains, to keep a tall page of addresses quick.
 for(int i=0;i<plain.size();++i){
  static const QRegularExpression chars(QStringLiteral("^[\\p{L}\\p{M}\\p{N}._%+,-]{8,}$"));
  if(!chars.match(plain.at(i)).hasMatch()||plain.at(i).startsWith(QLatin1String("www."),Qt::CaseInsensitive))continue;
  const auto lower=plain.at(i).toLower();const auto& here=candidates.at(i).rect;QStringList tried;
  for(qsizetype k=0;k<whole.size()&&tried.size()<64;++k){
   const auto& domain=domains.at(k);
   if(std::abs(candidates.at(whole.at(k)).rect.left()-here.left())>here.height()/2||tried.contains(domain))continue;
   tried.append(domain);
   int best=int(domain.size()/6)+1;qsizetype sign=-1;const auto start=lower.size()-domain.size();
   for(auto at=qMax<qsizetype>(1,start-best);at<qMin(lower.size(),start+best);++at)if(const int off=editDistance(lower.mid(at),domain);off<best){best=off;sign=at-1;}
   if(sign<1||!lower.at(sign-1).isLetterOrNumber()||lower.left(sign).count(letter)<3||!QStringLiteral("qcgadefo0").contains(lower.at(sign)))continue;
   readings.append({{i},lower.left(sign)+'@'+domain});break;
  }
 }
 // How far a domain is from the nearest one of the whole addresses at a left edge, of at most 64.
 const auto distance=[&](const QString& domain,int edge,int height){
  QStringList seen;int off=INT_MAX;
  for(qsizetype k=0;k<whole.size()&&seen.size()<64;++k){
   const auto& there=candidates.at(whole.at(k));
   if((std::abs(there.rect.left()-edge)>height/2&&std::abs(there.rect.left()+numberWidth(there)-edge)>height/2)||seen.contains(domains.at(k)))continue;
   seen.append(domains.at(k));off=qMin(off,editDistance(domain,QString(domains.at(k)).remove(other)));
  }
  return off;
 };
 int closest=0;
 for(const auto& [words,text,pieces]:std::as_const(readings)){
  const int i=words.first();const auto parts=word.match(text);
  if(!parts.hasMatch()||!parts.captured(1).contains(letter)||parts.captured(1)==QLatin1String("git"))continue;
  auto read=parts.captured(2).toLower();while(!read.isEmpty()&&!read.back().isLetterOrNumber())read.chop(1);
  // Without a dot or comma of its own the domain has eight letters or more (not mei@navajo).
  if(read.contains(dot)||QString(read).remove(other).size()>=8)read=dottedI(read);
  // The part after the last dot or comma, and what follows its last hyphen: no ending holds one (mei@web-de, vite@7.0.1-dev).
  const auto mark=read.lastIndexOf(dot);const auto label=read.mid(mark+1),tail=label.mid(label.lastIndexOf('-')+1);
  auto domain=read,host=read.left(qMax<qsizetype>(mark,0));domain.remove(other);host.remove(other);
  if(promptAfter(plain,candidates,words.last()))continue;
  const auto& here=candidates.at(i).rect;const int height=here.height();int left=here.left();
  if(i>0&&candidates.at(i-1).line==candidates.at(i).line&&!plain.at(i-1).contains('@')){const auto& before=candidates.at(i-1).rect;if(before.left()<left&&left-before.right()<=height/2)left=before.left();}
  const bool ending=known.match(read).hasMatch();
  const bool file=unit.match(read).hasMatch();
  // Where the word starts, or the one just before it, or the address after a number in either.
  QList<int> starts{here.left()};
  for(const int start:{here.left()+numberWidth(candidates.at(i)),left,left<here.left()?left+numberWidth(candidates.at(i-1)):left})if(!starts.contains(start))starts.append(start);
  for(const int edge:std::as_const(starts)){
   int column=0;bool alike=ending&&!pieces;QStringList tried,seen;
   for(qsizetype k=0;k<whole.size();++k){
    const auto& there=candidates.at(whole.at(k)).rect;
    if(whole.at(k)==i||(std::abs(there.left()-edge)>height/2&&std::abs(there.left()+numberWidth(candidates.at(whole.at(k)))-edge)>height/2))continue;
    column+=std::abs(there.top()-here.top())<=7*height;
    const auto& end=ends.at(k);const int most=int(end.size()/3);
    // #3220: nearly the domain of a whole address there (one letter in four may differ, in six for pieces), and longer than it is without its
    // ending. A host that starts with the company's own name (mei@saltmarsh1, mei@saltmarsh-nas) must show half of the ending.
    if(!alike&&!file&&(!pieces||!ending||label==end)&&domain.size()>=8&&seen.size()<64&&!seen.contains(domains.at(k))){
     seen.append(domains.at(k));auto full=domains.at(k);const auto host=full.left(full.lastIndexOf('.')).remove(other);full.remove(other);
     const auto wrong=full.size()/(pieces?6:4);
     alike=domain.size()>host.size()&&std::abs(domain.size()-full.size())<=wrong&&read.count('-')<=domains.at(k).count('-')&&editDistance(domain,full)<=wrong
      &&(!domain.startsWith(host)||editDistance(domain.mid(host.size()),end)<=end.size()/2);
    }
    if(alike||pieces||tried.contains(end))continue;
    tried.append(end);
    // The part after a dot or comma is the ending. With no such mark the dot was lost, and the last letters are.
    if(!host.isEmpty())alike=label==end||(domain.size()>=8&&tail==label&&editDistance(label,end)<=most);
    else if(domain.size()>=8)for(qsizetype n=qMax<qsizetype>(3,end.size()-most);!alike&&n<=end.size()+most&&n+3<=tail.size();++n)alike=editDistance(tail.right(n),end)<=most;
   }
   if(!alike||column<2)continue;
   if(pieces){
    // The words after it have to bring the domain nearer than it is alone ("papermoonexample to"), and of several readings the nearest
    // counts, the shorter one of two alike ("papermoon example.or g").
    const int off=distance(domain,edge,height);const bool again=!found.isEmpty()&&found.last().first()==i;
    if(off>=distance(plain.at(i).mid(plain.at(i).indexOf('@')+1).toLower().remove(other),edge,height)||(again&&found.last().size()>1&&off>=closest))continue;
    if(again)found.removeLast();
    closest=off;
   }
   found.append(words);break;
  }
 }
 return found;
}
// #2825: the "@" of an address read as a letter or sign that looks like it ("corpusGexample.invalid"): one of G, Q, W, ® or ©
// between small letters or digits, before a domain with a known ending, in a word recognition wasn't sure of. A name in mixed
// case (MovieGasm.com, docs.openGraph.org) has the same shape, so a letter counts only before a mail provider's domain or
// example.com and its like. Returns the word with its "@", or nothing.
QString signAsAt(const QString& word,int confidence) {
 static const QRegularExpression shape(QStringLiteral("^[(<\"'\\x{201c}]?(?:mailto:)?[\\p{L}\\p{N}][\\p{L}\\p{N}._%+-]*[a-z0-9]([GQW\\x{ae}\\x{a9}])([a-z0-9][a-z0-9-]+(?:\\.[a-z0-9-]+)*\\.(?:com|net|org|edu|gov|example|invalid|info|dev|app|de|uk|eu|io|co|fr|nl|es|it|pl|se|ch|at|be|ca|au|us|me))[.,;)>\"'\\x{201d}]*$")),
  provider(QStringLiteral("^(?:mail\\.)?(?:example|gmail|googlemail|outlook|hotmail|live|yahoo|icloud|proton|protonmail|gmx)\\."));
 if(confidence>=90||word.contains('@'))return {};
 const auto found=shape.match(word);if(!found.hasMatch())return {};
 if(found.captured(1).front().isLetter()&&!provider.match(found.captured(2)).hasMatch())return {};
 auto out=word;out[found.capturedStart(1)]='@';
 return wholeAddress(out)?out:QString();
}
// guess: also put back what recognition lost inside a word.
QList<QString> emailView(const QList<QString>& plain,const QList<RecognizedWord>& candidates,bool guess=true) {
 static const QRegularExpression letters(QStringLiteral("^[A-Za-z]{2,24}$"));
 QList<QString> out=plain;
 // #1942: an "l" just before the "@" read as "|" (tanaka.|@mail.aperture.com).
 for(auto& word:out){const auto at=word.indexOf('@');if(at>1&&word.at(at-1)=='|'&&(word.at(at-2).isLetterOrNumber()||word.at(at-2).isMark()||word.at(at-2).isLowSurrogate()||QStringLiteral("._%+-").contains(word.at(at-2))))word[at-1]='l';}
 if(guess)for(auto& word:out)if(word.contains('@'))if(const auto dotted=commaAsDot(word);!dotted.isEmpty())word=dotted;
 if(guess)for(qsizetype i=0;i<out.size();++i)if(const auto sign=signAsAt(out.at(i),candidates.at(i).confidence);!sign.isEmpty())out[i]=sign;
 for(qsizetype i=0;i+1<plain.size();++i){
  const auto at=out.at(i).indexOf('@');
  const auto& word=candidates.at(i).rect;const auto& next=candidates.at(i+1).rect;
  const bool beside=next.left()-(word.right()+1)<=qMax(word.height(),next.height());
  const bool wide=word.width()*10>word.height()*11;
  // #1975: and only before a top-level domain as written, one case throughout: a country's two letters
  // or a common name ("kenji@gmail" "com"), not a logo's word after an icon read as "@" ("cri@Duzz" "Live").
  // A common name may be read in mixed case ("ops@example" "CoM"; Sol S7 on #1976).
  // Names that are ordinary words too (live, one, page…) only in one case: "Live" after a logo is no
  // domain (cri@Duzz Live), "live" may be (Sol S13 on #1976).
  static const QSet<QString> common{"com","net","org","edu","gov","mil","int","info","biz","pro","io","ai","app","dev","co","tv","xyz","eu","asia","invalid","example","internal"};
  static const QSet<QString> words{"name","me","cloud","online","site","tech","email","mail","page","blog","shop","store","news","club","space","host","test","local","lan","home","live"};
  const auto& tld=plain.at(i+1);
  const bool single=tld==tld.toLower()||tld==tld.toUpper();
  // #3002: a word of two letters, or a name that is a word, is no ending when the sentence goes on after it ("mei@laptop to
  // restart it"), unless it stands clearly closer than the next word ("luca@posta it  said"). "de" is left out: most
  // addresses that end in a country end in it.
  static const QSet<QString> shorts{"al","am","an","as","at","be","by","da","di","do","du","el","en","er","es","et","go","he","if","il","im","in","is","it","la","le","me","my","na","ne","no","ob","of","on","or","se","si","so","su","te","to","un","up","us","va","we","wo","zu"};
  const auto inSentence=[&]{
   if(i+2>=plain.size()||candidates.at(i+2).line!=candidates.at(i+1).line||plain.at(i+2).isEmpty()||!(plain.at(i+2).front().isLetterOrNumber()||plain.at(i+2).front()=='@'))return false;
   const auto& after=candidates.at(i+2).rect;const int before=next.left()-(word.right()+1),behind=after.left()-(next.right()+1);
   return (behind-before)*10<=qMax(word.height(),next.height())*3;};
  if(at>0&&at+1<out.at(i).size()&&!out.at(i).mid(at).contains('.')&&beside&&wide&&candidates.at(i+1).line==candidates.at(i).line&&letters.match(tld).hasMatch()&&((single&&(tld.size()==2||words.contains(tld.toLower())))||common.contains(tld.toLower()))&&!((shorts.contains(tld.toLower())||words.contains(tld.toLower()))&&inSentence()))out[i]+='.';
 }
 QList<qsizetype> whole;
 if(guess)for(qsizetype i=0;i<plain.size();++i)if(wholeAddress(plain.at(i)))whole.append(i);
 if(guess)for(qsizetype i=0;i<plain.size();++i){
  // #2954: an "@" read as "(@" ("ada(@mail.example"), before a domain that ends like one, not a call's
  // annotation (run(@javax.annotation.Nullable). A dot in it can be read as a comma (#3220).
  static const QRegularExpression bracket(QStringLiteral("^[(<]?[\\p{L}\\p{N}][\\p{L}\\p{M}\\p{N}._%+-]*(\\()@[A-Za-z0-9-]+(?:[.,][A-Za-z0-9-]+)*[.,](?:[a-z]{2}|com|net|org|edu|gov|mil|int|info|biz|app|dev|example|invalid|test)[.,;)>]*$"));
  if(!out.at(i).contains('@'))continue;
  // A closing bracket belongs to one before the name, or it is a call's (require(@app.js)).
  if(const auto m=bracket.match(out.at(i));m.hasMatch()&&(out.at(i).front()=='('||!out.at(i).contains(')'))){out[i].remove(m.capturedStart(1),1);if(const auto dotted=commaAsDot(out.at(i));!dotted.isEmpty())out[i]=dotted;}
  else if(const auto dot=out.at(i)==plain.at(i)?lostDot(plain,candidates,i,whole):-1;dot>0)out[i].insert(dot,'.');
 }
 return out;
}
// OCR supplies line identities and word rectangles, not block identities. Treat
// aligned, vertically adjacent lines as one block; a paragraph gap starts another.
struct Line {QRect box;int characters=0;int width=0;int block=0;};
QSet<int> wrappingLines(const QList<RecognizedWord>& candidates) {
 QMap<int,Line> lines;
 for(const auto& word:candidates){auto& line=lines[word.line];line.box=line.box.united(word.rect);line.characters+=word.text.size();line.width+=word.rect.width();}
 int block=0;const Line* previous=nullptr;
 for(auto& line:lines){
  const auto average=double(line.width)/qMax(1,line.characters);
  if(previous&&(line.box.top()<=previous->box.top()||line.box.top()-previous->box.top()>2*qMax(line.box.height(),previous->box.height())||std::abs(line.box.left()-previous->box.left())>1.5*average))++block;
  line.block=block;previous=&line;
 }
 QMap<int,Line> blocks;
 for(const auto& line:std::as_const(lines)){auto& group=blocks[line.block];group.box=group.box.united(line.box);group.characters+=line.characters;group.width+=line.width;}
 QMap<int,int> peers;
 for(const auto& line:std::as_const(lines)){const auto& group=blocks[line.block];const double character=double(group.width)/qMax(1,group.characters);if(group.box.right()-line.box.right()<=0.5*character)++peers[line.block];}
 QSet<int> full;
 for(auto it=lines.cbegin();it!=lines.cend();++it){
  const auto& line=it.value();const auto& group=blocks[line.block];const double character=double(group.width)/qMax(1,group.characters);
  const auto next=std::next(it);if(next==lines.cend()||next->block!=line.block)continue;
  const int otherPeers=peers[line.block]-(group.box.right()-line.box.right()<=0.5*character?1:0);
  // A candidate may fall 1.5 characters short. Supporting lines must actually
  // reach the column (within half a character), so short prose is not evidence.
  if(otherPeers>=2&&group.box.right()-line.box.right()<=1.5*character)full.insert(it.key());
 }
 return full;
}
bool wrapEvidence(const QString& left,const QString& right,const QString& category,bool full) {
 if(left.isEmpty()||right.isEmpty())return false;
 if(full)return true;
 // Name and list terms (#1618) join across a line that ends or starts with a
 // character that joins their parts.
 const QString punctuation=category=="email"?QStringLiteral("@.-_+"):category=="ip"?QStringLiteral(".:"):category=="phone"||category=="card"?QStringLiteral(" .-()"):category=="name"||category=="list"?QStringLiteral("-_."):QString();
 // Two "_" at the start of an email's line are a cell's border (#3225), one may be the rest of a name.
 if(punctuation.contains(left.back())||(punctuation.contains(right.front())&&!(category=="email"&&right.startsWith(QLatin1String("__")))))return true;
 if(category!="key")return false;
 static const QRegularExpression alphabet(QStringLiteral("^[A-Za-z0-9+/_=.-]+$"));
 return alphabet.match(left).hasMatch()&&alphabet.match(right).hasMatch();
}
// #1840: recognition may split an address in its local part, at a dot or with
// the dot lost ("jane." or "jane", then "doe@example.com"). Measured on
// putgd-ocr, the two boxes then overlap (by 1 to 20 px), while the space after a
// sentence before an address stays open (a quarter of a character or more) and
// ordinary words before one at most touch. A word of local-part characters
// joins the next word on its line when their boxes overlap and that word goes
// on to the "@", itself or through more such words; the joined part starts with
// a letter or digit, as the email rule needs. Entry i is true when word i joins
// word i - 1.
bool splitAddress(const QString& left,const QString& right,const QRect& a,const QRect& b);
QList<bool> localJoins(const QList<QString>& words,const QList<RecognizedWord>& candidates) {
 static const QRegularExpression part(QStringLiteral("^[\\p{L}\\p{M}\\p{N}._%+-]+$")),address(QStringLiteral("^[\\p{L}\\p{M}\\p{N}._%+-]+@"));
 QList<bool> local(words.size()+1,false);
 for(int i=int(words.size())-1;i>0;--i){
  const auto& before=candidates.at(i-1);const auto& after=candidates.at(i);
  // #2988: or when an underscore ends or starts one of them ("agnes" "_moreau@…"), at a split's distance (0.12 of the
  // line's height measured, 0.3 and more for a space). A blank to fill in ("Email ___") is no part of an address.
  const auto blank=[](const QString& t){return std::none_of(t.cbegin(),t.cend(),[](QChar c){return c.isLetterOrNumber();});};
  const bool underscore=(words.at(i-1).endsWith('_')||words.at(i).startsWith('_'))&&!blank(words.at(i-1))&&!blank(words.at(i));
  if(after.line!=before.line||after.rect.left()>before.rect.right()+(underscore?0.2*qMax(before.rect.height(),after.rect.height()):0)||!part.match(words.at(i-1)).hasMatch())continue;
  // The last label of a domain whose dot was restored ("alice@example." "com") starts no address.
  static const QRegularExpression restored(QStringLiteral("^[\\p{L}\\p{N}][\\p{L}\\p{M}\\p{N}._%+-]*@[A-Za-z0-9-]+\\.$"));
  if(i>1&&candidates.at(i-2).line==before.line&&restored.match(words.at(i-2)).hasMatch())continue;
  // #3240: or to a word that the "@" of its address was cut from ("jane.ro" "e29" "@mail.example.net").
  local[i]=address.match(words.at(i)).hasMatch()||(part.match(words.at(i)).hasMatch()&&(local.at(i+1)
   ||(i+1<words.size()&&words.at(i+1).startsWith('@')&&candidates.at(i+1).line==after.line&&splitAddress(words.at(i),words.at(i+1),after.rect,candidates.at(i+1).rect))));
 }
 for(int i=1;i<words.size();++i)if(local.at(i)&&!local.at(i-1)&&!words.at(i-1).front().isLetterOrNumber())local[i]=false;
 return local;
}
// #1942: recognition splits an address at its "@" or before a dot of its domain
// ("zoe.sato8" "@wayne-corp.ai", "diego-reyes@" "mail.fabrikam.com", "kenji@gmail"
// ".com"), leaving a gap a quarter of the line's height (at most 0.47 measured), while
// a word before an @-mention stands at least half a line's height off (0.53 in 95%).
// Two words on a line split so, at most 0.45 line heights apart, read as one.
bool splitAddress(const QString& left,const QString& right,const QRect& a,const QRect& b) {
 if(left.isEmpty()||right.size()<2||b.left()-(a.right()+1)>0.45*qMax(a.height(),b.height()))return false;
 // As the email rule reads them: a local part's tail after any opening punctuation ("<jane", "jane+"),
 // and a domain's first label.
 static const QRegularExpression local(QStringLiteral("[\\p{L}\\p{N}][\\p{L}\\p{M}\\p{N}._%+-]*$")),domain(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9-]*\\.[A-Za-z0-9]")),
  complete(QStringLiteral("@[A-Za-z0-9.-]*\\.[A-Za-z]{2,}$")),country(QStringLiteral("^\\.[A-Za-z]{2}[,;:)>\\]]?$"));
 if(right.front()=='@')return !left.contains('@')&&local.match(left).hasMatch()&&domain.match(right.mid(1)).hasMatch();
 if(left.back()=='@')return left.count('@')==1&&local.match(left.chopped(1)).hasMatch()&&domain.match(right).hasMatch();
 // Before a domain dot only while the domain is still unfinished ("kenji@gmail" ".com"): a whole
 // address is not extended into a name after it ("alice@example.com" ".env").
 // A country code may still follow a whole domain ("alice@example.co" ".uk", Sol on #1956).
 return left.count('@')==1&&left.indexOf('@')>0&&(!complete.match(left).hasMatch()||country.match(right).hasMatch())&&right.front()=='.'&&right.at(1).isLetterOrNumber();
}
// #2921: small type can be read with an address's domain in pieces, at any letter ("nadia@examp" "le.org"). While the part
// after the "@" has no known ending, the next words of its line go on with it, each at most 0.28 line heights away (real
// spaces are 0.3 and more in most fonts). Nothing joins unless the pieces together end in a known domain ending, so a
// host or a mention before ordinary words stays as read ("ask mei@laptop about it"). In small proportional type a real
// space is as narrow as a false one, so a word between a host and a whole domain also keeps them apart ("deploy@planet for
// studio.dev"). That leaves some domains in three pieces as read ("nadia@har" "bor" "post.example"). The pieces are taken
// as recognition read them, before emailView() put a dot back. Entry i is true when word i joins word i - 1.
QList<bool> domainJoins(const QList<QString>& words,const QList<RecognizedWord>& candidates) {
 // What may follow an address in its word.
 static const QString after=QStringLiteral("[.,;:)>\"'\\x{201d}]*$");
 static const QRegularExpression start(QStringLiteral("^[(<\"'\\x{201c}]?(?:mailto:)?[\\p{L}\\p{N}][\\p{L}\\p{M}\\p{N}._%+-]*@[A-Za-z0-9.-]*$")),piece(QStringLiteral("^[A-Za-z0-9.-]+")+after),
  ended(QStringLiteral("@[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?(?:\\.[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?)*\\.(?:com|net|org|edu|gov|mil|int|info|biz|io|ai|app|dev|co|eu|uk|de|fr|nl|es|it|pl|se|ch|at|be|ca|au|us|example|invalid"
   "|me|tv|cc|fm|gd|xyz|cloud|tech|online|site|store|blog|page|email|social|jp|br|in|nz|ie|no|dk|fi|cz|pt|gr|hu|ro|ru|ua|tr|cn|kr|hk|sg|za|mx|ar|cl|il|ae|sk|si|hr|lt|lv|ee|lu)")+after,QRegularExpression::CaseInsensitiveOption),
  // The rest of an ending in two pieces: ".co" ".uk", ".co." "uk", ".co" "m", ".in" "fo".
  country(QStringLiteral("^\\.[A-Za-z]{2}")+after),second(QStringLiteral("^[A-Za-z]{2}")+after),bare(QStringLiteral("^[A-Za-z]+")+after),
  // A word of its own or a version, but no piece that a hyphen cuts ("le-" "post.com", "ern" "-post.com").
  between(QStringLiteral("^(?:[A-Za-z0-9]+(?:-[A-Za-z0-9]+)*|v?\\d+(?:\\.\\d+)+)\\.?$")),abbreviation(QStringLiteral("^[A-Za-z]\\.[A-Za-z]\\.$")),
  domain(QStringLiteral("^\\.?[A-Za-z0-9][A-Za-z0-9-]{2,}(?:\\.[A-Za-z0-9-]+)*\\.[A-Za-z]{2,}")+after),brief(QStringLiteral("^(?:(?:[A-Za-z0-9][A-Za-z0-9-]*)?\\.)+[A-Za-z]{2,}")+after);
 // After these even a short domain is one of its own ("for go.dev"), and so is an ending (".pl").
 static const QSet<QString> small{"a","about","after","and","are","as","at","before","but","by","for","from","has","if","in","into","is","like","not","of","off","on","onto","or","over","see","so","than","the","then","this","to","under","use","via","was","when","with",
  "und","oder","auf","aus","bei","für","ist","mit","nach","von","zu","et","ou","pour","sur","avec","est","y","o","con","para","por","en","op","van","met","voor","naar","e","di","per","su"};
 const auto capitals=[](const QString& text){return text==text.toUpper();};
 QList<bool> joins(words.size(),false);
 for(int i=0;i+1<words.size();++i){
  if(!words.at(i).contains('@'))continue;
  const auto& read=candidates.at(i).text;auto text=read.contains(QLatin1String("(@"))?words.at(i):read;
  if(text.count('@')!=1||!start.match(text).hasMatch())continue;
  bool whole=ended.match(text).hasMatch();int last=i;
  for(int k=i+1;k<words.size()&&k<=i+8;++k){
   const auto& a=candidates.at(k-1).rect;const auto& b=candidates.at(k).rect;const auto& before=words.at(k-1);const auto& next=words.at(k);
   const int height=qMax(a.height(),b.height());
   if(candidates.at(k).line!=candidates.at(i).line||b.left()<=a.left()||std::abs(b.center().y()-a.center().y())*2>height||!piece.match(next).hasMatch())break;
   // A hyphen of its own is a dash between words unless it is closer still.
   if(b.left()-(a.right()+1)>(before==QLatin1String("-")||next==QLatin1String("-")?0.15:0.28)*height)break;
   // A sentence that ends and the next one ("first." "At noon", "first." "IT works"), but not an address in capitals.
   const bool sameCase=capitals(text)||!capitals(next);
   if(text.endsWith('.')&&next.front().isUpper()&&!(capitals(text)&&capitals(next)))break;
   if(whole&&!(country.match(next).hasMatch()||(text.endsWith(QLatin1String(".co."),Qt::CaseInsensitive)&&second.match(next).hasMatch()&&sameCase)
    ||(text.back().isLetter()&&bare.match(next).hasMatch()&&ended.match(QStringLiteral("a@a")+text.mid(text.lastIndexOf('.'))+next).hasMatch())))break;
   text+=next;
   if(ended.match(text).hasMatch()){last=k;whole=true;}else if(whole)break;
  }
  // The word after a bare "@" is the domain's first piece, not a word after a host ("jonas@" "ex" "ample.net").
  bool apart=false;QString tail;
  for(int j=last;j>i+(read.endsWith('@')?2:1)&&!apart;--j){
   tail.prepend(words.at(j));const auto& word=words.at(j-1);
   // An abbreviation is a word of its own before anything ("e.g." "in docs"), and so is a word with a full stop before
   // an ending that is a word ("first." "it works").
   static const QSet<QString> endingWords{"at","be","in","it","me","no","us"};
   apart=abbreviation.match(word).hasMatch()||(between.match(word).hasMatch()&&(domain.match(tail).hasMatch()||((small.contains(word.toLower())||word.chopped(1).contains('.'))&&brief.match(tail).hasMatch())
    ||(word.endsWith('.')&&endingWords.contains(tail.left(2).toLower())&&second.match(tail).hasMatch())));}
  if(apart)continue;
  for(int j=i+1;j<=last;++j)joins[j]=true;
  i=last;
 }
 return joins;
}
// Every character keeps its word owner. Both views retain an unsupported
// line boundary; only the wrapped view removes a supported boundary entirely. columns: the words as wide as their
// boxes, to stop at a column gap (columnGap), or null to join across.
struct Joined {QString text;QList<int> owner;};
// #1939: two words of one line with more than about two characters between them are two fields, not
// one number: table and log columns, calendar cells (17 18 19 ...), year headers. A word space, and two
// spaces in a monospace font, stay a join. The gap is measured against the wider glyph of the two words.
bool columnGap(const QList<QString>& words,const QList<RecognizedWord>& candidates,int i) {
 if(i<=0||candidates.at(i).line!=candidates.at(i-1).line)return false;
 const auto& a=candidates.at(i-1).rect;const auto& b=candidates.at(i).rect;
 // Words of one line stacked rather than side by side (a wrapped row read as one line) are no column.
 if(b.left()<a.left())return false;
 const auto glyph=[&](int w){return double(candidates.at(w).rect.width())/qMax<qsizetype>(1,words.at(w).size());};
 const double ga=glyph(i-1),gb=glyph(i);
 if(b.left()-a.right()>2.5*qMax(ga,gb))return true;
 // #2332: two clean numeric words at clearly different font sizes (a KPI headline metric beside a
 // smaller subtitle count, "707" beside "10,312") are separate fields, not one phone or card number.
 // Narrow digits like "1" in a proportional font keep the same box height and top edge, so require
 // the wider-glyph word to also be taller with a real vertical size or top-edge step, keep glyph
 // aspect plausible (skip merged multi-word OCR boxes wider than 1.25x their height), and leave
 // words with letters/punctuation or explicit dialling syntax ("+", "(") intact.
 const auto& wa=words.at(i-1);const auto& wb=words.at(i);
 const auto numericToken=[](const QString& w){
  return hasDigit(w)&&std::all_of(w.cbegin(),w.cend(),[](QChar c){return (c>='0'&&c<='9')||c=='-'||c=='.';});
 };
 if(numericToken(wa)&&numericToken(wb)&&a.width()>0&&b.width()>0&&qMin(a.height(),b.height())>=6){
  const auto& big=ga>=gb?a:b;const auto& small=ga>=gb?b:a;
  const double gBig=qMax(ga,gb),gSmall=qMin(ga,gb);
  const int topDrop=small.top()-big.top();
  if(gBig<=1.25*big.height()&&gBig>=1.45*gSmall&&big.height()>small.height()
     &&(big.height()*100>=small.height()*135||(topDrop>=2&&topDrop*4>=big.height())))return true;
 }
 return false;
}
// #2964: how word i ends its line. In a mail list such a line reaches the right edge like wrapped text, but none of these
// is the start of an address that goes on in the next row. A time (14:56, 2:56 p.m.) never is. A date, a weekday or a short
// number in a column of its own (Dec 21, Mon, 12/21/26, 42) still is when the address wraps at a mark (jan / @example.com).
enum class LineEnd {Text,Time,Date};
LineEnd lineEnd(const QList<QString>& words,const QList<RecognizedWord>& candidates,int i) {
 static const QRegularExpression time(QStringLiteral("^\\d{1,2}:\\d{2}(?::\\d{2})?(?:[ap]\\.?m\\.?)?$"),QRegularExpression::CaseInsensitiveOption),half(QStringLiteral("^[ap]\\.?m\\.?$"),QRegularExpression::CaseInsensitiveOption),
  date(QStringLiteral("^(?:\\d{1,4}[,.]?|\\d{1,4}(?:[/.-]\\d{1,4}){1,2}|today|yesterday|(?:mon|tue|tues|wed|thu|thur|thurs|fri|sat|sun)(?:day|sday|nesday|rsday|urday)?[,.]?|(?:jan|feb|mar|apr|may|june?|july?|aug|sept?|oct|nov|dec)[,.]?|january|february|march|april|august|september|october|november|december)$"),QRegularExpression::CaseInsensitiveOption);
 const auto is=[&](const QRegularExpression& shape,int k){return shape.match(words.at(k)).hasMatch();};
 const auto line=candidates.at(i).line;
 if(is(time,i)||(is(half,i)&&i>0&&candidates.at(i-1).line==line&&is(time,i-1)))return LineEnd::Time;
 for(int k=i;k>=0&&k>i-3&&candidates.at(k).line==line&&is(date,k);--k)if(columnGap(words,candidates,k))return LineEnd::Date;
 return LineEnd::Text;
}
Joined join(const QList<QString>& words,const QList<RecognizedWord>& candidates,bool wrapped,const QString& category,const QSet<int>& full,bool splits=true,const QList<QString>* columns=nullptr) {
 Joined joined;
 const auto local=category=="email"?localJoins(words,candidates):QList<bool>(words.size()+1,false);
 const auto pieces=category=="email"&&splits?domainJoins(words,candidates):QList<bool>(words.size(),false);
 for(int i=0;i<words.size();++i){
  const bool boundary=i>0&&candidates.at(i).line!=candidates.at(i-1).line;
  const auto end=boundary&&category=="email"?lineEnd(words,candidates,i-1):LineEnd::Text;
  const bool evidence=boundary&&end!=LineEnd::Time&&wrapEvidence(words.at(i-1),words.at(i),category,full.contains(candidates.at(i-1).line)&&end!=LineEnd::Date);
  const bool wrap=wrapped&&evidence;
  // An IPv6 address read as two words split at a colon is one address.
  static const QRegularExpression fragment(QStringLiteral("^[0-9A-Fa-f:]+$")),ending(QStringLiteral("^[0-9A-Fa-f:]+[,;.)]?$"));
  bool colon=i>0&&!boundary&&category=="ip"&&(words.at(i-1).endsWith(':')||words.at(i).startsWith(':'))&&fragment.match(words.at(i-1)).hasMatch()&&ending.match(words.at(i)).hasMatch();
  // #1939: so is an IPv4 address recognition split at a dot (148 .98.250.123:443), when the two boxes
  // are no further apart than a word space and together they make one whole address.
  {static const QRegularExpression piece(QStringLiteral("^[0-9.]+(?:[:/][0-9]{1,5})?$"));
   if(i>0&&!boundary&&category=="ip"&&(words.at(i-1).endsWith('.')||words.at(i).startsWith('.'))&&piece.match(words.at(i-1)).hasMatch()&&piece.match(words.at(i)).hasMatch()){
    const auto& l=candidates.at(i-1).rect;const auto& r=candidates.at(i).rect;
    const double glyph=qMax(double(l.width())/qMax<qsizetype>(1,words.at(i-1).size()),double(r.width())/qMax<qsizetype>(1,words.at(i).size()));
    static const QRegularExpression whole(QStringLiteral("^\\d{1,3}(?:\\.\\d{1,3}){3}(?:[:/][0-9]{1,5})?$"));
    if(r.left()>=l.left()&&r.left()-l.right()<=1.5*glyph&&whole.match(words.at(i-1)+words.at(i)).hasMatch())colon=true;}}
  // The email view restored a lost dot after the domain: its last label follows at once.
  // Not after a whole address that ends a sentence ("alice@example.net." then "jane+" "tag@…"),
  // when this word starts a local-part join: then it begins another address.
  QString domain=i>0?words.at(i-1).mid(words.at(i-1).indexOf('@')+1):QString();domain.chop(1);
  // #1942: only after a local part: a handle ("@support.") ends its sentence and starts no address.
  // And only before a label: a letter, or a digit that goes on to a dot ("jane@mx." "2fa.example.com");
  // a sentence's period then "2026" is no domain (Sol on #1956).
  static const QRegularExpression labels(QStringLiteral("^[0-9][A-Za-z0-9-]*\\.[A-Za-z]"));
  const bool label=i>0&&!words.at(i).isEmpty()&&(words.at(i).front().isLetter()||labels.match(words.at(i)).hasMatch());
  const bool dotted=i>0&&!boundary&&category=="email"&&words.at(i-1).indexOf('@')>0&&words.at(i-1).endsWith('.')&&label&&!(local.value(i+1)&&domain.contains('.'));
  if(i>0&&!wrap&&!colon&&!dotted&&!local.at(i)&&!pieces.at(i)&&!(splits&&category=="email"&&!boundary&&splitAddress(words.at(i-1),words.at(i),candidates.at(i-1).rect,candidates.at(i).rect))){joined.text+=(boundary&&!evidence)||(columns&&columnGap(*columns,candidates,i))?'\n':' ';joined.owner.append(-1);}
  joined.text+=words.at(i);for(int k=0;k<words.at(i).size();++k)joined.owner.append(i);
 }
 return joined;
}
QList<int> owners(const Joined& joined,qsizetype start,qsizetype length) {
 QList<int> words;
 for(qsizetype i=start;i<start+length&&i<joined.owner.size();++i){const int word=joined.owner.at(i);if(word>=0&&(words.isEmpty()||words.last()!=word))words.append(word);}
 return words;
}
int digits(const QString& text) {return int(std::count_if(text.cbegin(),text.cend(),[](QChar c){return c>='0'&&c<='9';}));}
// #1975: a loopback or unspecified address (127.0.0.1:8000, 0.0.0.0, 0:0:0:0:0:0:0:1) names no host.
bool validIpv4(const QString& text) {
 const auto address=text.section(QLatin1Char('/'),0,0).section(QLatin1Char(':'),0,0);
 return !address.startsWith(QLatin1String("127."))&&address!=QLatin1String("0.0.0.0");
}
bool validIpv6(const QString& text) {
 if(text.count("::")>1||text.contains(":::"))return false;
 // #2851: small text's "::" is often read as ":". Three groups or more that open as a public, private or link-local
 // address and hold a letter after that are one with a colon lost (2001:db8:42), not a time or a ratio.
 static const QRegularExpression lost(QStringLiteral("^(?:[23][0-9A-Fa-f]{3}|[Ff][CcDd][0-9A-Fa-f]{2}|[Ff][Ee]80)(?=[0-9:]*:[0-9]{0,3}[A-Fa-f])(?::[0-9A-Fa-f]{1,4}){2,6}$"));
 if(lost.match(text).hasMatch())return true;
 const bool compressed=text.contains("::");
 QStringList groups;for(const auto& part:text.split(':'))if(!part.isEmpty())groups.append(part);
 static const QRegularExpression hex("^[0-9A-Fa-f]{1,4}$");
 for(const auto& group:groups)if(!hex.match(group).hasMatch())return false;
 if(compressed?groups.size()>7:groups.size()!=8)return false;
 static const QRegularExpression zero("^0+$"),last("^0*[01]$");
 if(!groups.isEmpty()&&(text.endsWith(QLatin1String("::"))?zero:last).match(groups.last()).hasMatch()&&std::all_of(groups.cbegin(),groups.cend()-1,[](const QString& g){return zero.match(g).hasMatch();}))return false;
 if(!compressed&&(text.startsWith(':')||text.endsWith(':')))return false;
 // Short forms like a::b are too common in code to call an address.
 return groups.size()>=3||(compressed&&std::any_of(groups.cbegin(),groups.cend(),[](const QString& g){return g.size()==4;}));
}
// Keys and tokens are matched line by line, as recognition really returns
// them: a long run is often split into several words with erratic boxes and
// gaps no wider than a word space, a dot or underscore may be lost or read as
// another sign, and letters are confused (l and 1, O and 0, a and g). So the
// words of one line that are made of the token alphabet (allowing a little
// recognition noise) are joined without spaces into segments, and a segment
// is marked when it carries a known prefix, starts a JSON web token, or has
// the shape of a hex or base64 run (see base64Run for what keeps ordinary
// interface text out). A PEM block is found by its BEGIN and END lines.
bool tokenCharacter(QChar c) {return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||QStringLiteral("+/=_-.:,").contains(c);}
// A word that can be part of a token: the token alphabet, with at most one
// misread character (a bracket, an accented letter, a currency sign) in eight,
// and always one.
// loose (#1894): one in four, for passwords and connection strings, which use symbols freely.
bool tokenPiece(const QString& word,bool loose=false) {
 if(word.isEmpty())return false;
 // An assignment is one, whatever its value's symbols (PASSWORD='R!$^&*()#', Sol on #1903).
 static const QRegularExpression assigned(QStringLiteral("^(?:\\d{1,5}|[{\\[(,+-]{1,3})?[\"'`\u201C\u2018]?[A-Za-z_][A-Za-z0-9_.-]{1,63}[\"'`\u201D\u2019]?[=:]\\S"));
 if(loose&&assigned.match(word).hasMatch())return true;
 // #1820: quotes around a word are punctuation, not misread characters ("“AKIA…" in an editor's string).
 static const QString quotes=QStringLiteral("\"'`\u201C\u201D\u2018\u2019\u00AB\u00BB");
 qsizetype from=0,to=word.size();
 while(from<to&&quotes.contains(word.at(from)))++from;
 while(to>from&&quotes.contains(word.at(to-1)))--to;
 if(from==to)return false;
 // Only around a token-like inside: 8 characters or more with a digit or a capital ("“note”" stays a word).
 {bool marked=false;for(qsizetype i=from;i<to;++i)marked=marked||word.at(i).isDigit()||word.at(i).isUpper();if(to-from<8||!marked){from=0;to=word.size();}}
 // Loose: closing quotes and brackets ending the word ("fox\"}") are a value's end, not noise (Sol on #1916).
 // A word of closers alone ("}]") is no piece: it would end a detached value's segment.
 static const QString closers=QStringLiteral("\"'`}])\u201D\u2019,;");
 if(loose&&std::all_of(word.cbegin(),word.cend(),[](QChar c){return closers.contains(c);}))return false;
 if(loose)while(to>from+1&&closers.contains(word.at(to-1)))--to;
 // #2825: in monospace fonts Tesseract can read a hyphen in a dashed token prefix as an em-dash, en-dash or minus
 // ("sk—proj—…", "sk—ant—ap103-…", "alpat—…"). Don't count those dashes as noise in words opening with such a prefix.
 static const QRegularExpression dashedPrefix(QStringLiteral("^(?:sk[\u2013\u2014\u2212-]{1,2}(?:proj|svcacct|admin|ant[\u2013\u2014\u2212-])|(?:[ga][lLiI1|]{1,2}pat|[xX]{1,2}[o0O]{1,2}[xX]{1,2}(?:[abposr]|b?[ABDPOSR]))[\u2013\u2014\u2212-])"));
 const bool hasDashedPrefix=dashedPrefix.match(word,from,QRegularExpression::NormalMatch,QRegularExpression::AnchorAtOffsetMatchOption).hasMatch();
 const bool isSkPrefix=hasDashedPrefix&&word.mid(from,2)==QLatin1String("sk");
 int noise=0;
 for(qsizetype i=from;i<to;++i){
  const auto c=word.at(i);
  if(!tokenCharacter(c)){
   if(c.isSpace())return false;
   if(hasDashedPrefix&&(c==QChar(0x2013)||c==QChar(0x2014)||c==QChar(0x2212)))continue;
   ++noise;
  }
 }
 if(isSkPrefix)return noise*3<=int(to-from)+2;
 return noise<=qMax(1,int(to-from)/(loose?4:8));
}
// #1971/#1972: how a word is shaped, as interface text or not. The word is cut at every character
// that is neither a letter nor a digit, and a part counts as ordinary when it is a lowercase,
// capitalized or upper-case word ("system", "House", "STORAGE"), a brand's or product's camel case of
// up to two humps ("SanDisk", "SKHynix", "NVMe"), a number of up to four digits ("512", "3}"), or
// such a number with a short unit ("90s", "16K", "512GB"). A part of four letters or more must also
// read as a word: a vowel (y counts) and no four consonants in a row, so random letters split from a
// token ("CupHsmkc", "QZKRMNXW"; Sol on #1973) are not ordinary. odd counts the characters of the
// other parts (a model number "SD8SB8U2", token text), ordinary those of the ordinary ones; spoken is
// set by an ordinary word of five letters or more, secret by a part that names a secret ("SECRET",
// "key", "token") or an equals sign (an assignment, "STRIPE_SECRET_KEY=sk_live_…").
struct WordShape {int odd=0;int ordinary=0;bool spoken=false;bool secret=false;};
WordShape wordShape(const QString& word) {
 static const QRegularExpression ordinary(QStringLiteral("^(?:[a-z]+|[A-Z][a-z]+|[A-Z]+|[A-Z]{1,3}[a-z]{2,}(?:[A-Z][a-z]{2,})?|[A-Z]{2,3}[a-z]|\\d{1,4}|\\d{1,4}[A-Za-z]{1,3})$"));
 static const QRegularExpression readable(QStringLiteral("^(?=.*[aeiouy])(?!.*[b-df-hj-np-tv-xz]{4})"));
 static const QSet<QString> secrets{"secret","secrets","key","keys","apikey","token","tokens","password","passwd","passcode","passcodes","pwd","pass","passphrase","auth","private","credential","credentials","bearer","session","cookie","signature"};
 WordShape shape;shape.secret=word.contains('=');qsizetype from=0;
 for(qsizetype i=0;i<=word.size();++i){
  if(i<word.size()&&word.at(i).isLetterOrNumber())continue;
  const auto part=word.mid(from,i-from);from=i+1;
  if(part.isEmpty())continue;
  const bool letters=std::all_of(part.cbegin(),part.cend(),[](QChar c){return c.isLetter();});
  const bool spoken=letters&&part.size()>=4&&readable.match(part.toLower()).hasMatch();
  if(letters&&secrets.contains(part.toLower()))shape.secret=true;
  if(!ordinary.match(part).hasMatch()||(letters&&part.size()>=4&&!spoken))shape.odd+=int(part.size());
  else{shape.ordinary+=int(part.size());shape.spoken=shape.spoken||(spoken&&part.size()>=5);}
 }
 return shape;
}
// Hex, as recognition misreads it: l, i, I, |, ! for 1; O, o, ©, ° for 0; S
// for 5; t and £ for f; € for e. At least 32 characters, at most one in twelve
// outside hex once mapped, and both digits and letters.
const QHash<QChar,QChar>& hexConfusions() {
 static const QHash<QChar,QChar> confused{{'l','1'},{'i','1'},{'I','1'},{'|','1'},{'!','1'},{'O','0'},{'o','0'},{QChar(0xa9),'0'},{QChar(0xb0),'0'},{'S','5'},{'t','f'},{QChar(0xa3),'f'},{QChar(0x20ac),'e'}};
 return confused;
}
bool hexRun(const QString& run) {
 const auto& confused=hexConfusions();
 if(run.size()<32)return false;
 int other=0,digits=0,letters=0,read=0;
 for(const auto raw:run){const auto c=confused.value(raw,raw);if(c>='0'&&c<='9')++digits;else if((c>='a'&&c<='f')||(c>='A'&&c<='F'))++letters;else ++other;if(c>='0'&&c<='9'&&raw!='o'&&raw!='O')++read;}
 // #1940: and one character in eight a digit as read: a receipt's leaders read as "ccooecoo" are hex
 // only through their o, while hex keeps its digits 2 to 9 however 0 and 1 are read. #1975: an upper-case
 // O is no digit either: a page's ornament read as "EOEOEOOOOOEOEO" (kakaku.com) is no hex; an l or I
 // read for a one still is (Sol S3 on #1976).
 return other*12<=run.size()&&digits*5>=run.size()&&letters*10>=run.size()&&read*8>=run.size();
}
// Base64 or base64url of random bytes: upper and lower case and digits, and a
// change of character class at least every third character on average.
// A run of one repeated character: a Twitter bearer token starts with 21 A's
// (AAAAAAAAAAAAAAAAAAAAA…). A masked or placeholder secret ("xxxxxxxxxxxxxxxx")
// has the same shape. At least 24 letters or digits, the three commonest
// characters (ignoring case) at least 85 % of them and the commonest alone four
// in five; prose never repeats one letter for so long, and rules of dashes or
// dots are not letters. #1975: four in five, no longer half: what recognition
// makes of a status page's uptime bars ("TEREEEREREEERERE…", "PULUUUUURU CURR")
// or a chart repeats two or three letters too, and so did a synthetic token of
// 36 identical letters whose prefix recognition lost ("oho aeaaaaaaeae aad"),
// now a limit.
bool repeatedRun(const QString& run) {
 // #1897: counted in an array (ASCII) and a hash for the rest: the fallback tries many windows.
 std::array<int,128> ascii{};QHash<QChar,int> other;int characters=0;
 for(const auto raw:run)if(raw.isLetterOrNumber()){const auto c=raw.toLower();if(c.unicode()<128)++ascii[c.unicode()];else ++other[c];++characters;}
 if(characters<24||characters*10<int(run.size())*9)return false;
 // #1940: what recognition makes of drawn noise is no token: its commonest letters as read (case kept,
 // up to four of them making 85 % of its letters, which are four in five of its letters and digits) all
 // from one of these: a meter's bars (htop and btop's [|||||] read as IIIITTTT EEE) or a receipt's dotted
 // leaders (ccooecoo, eeeneeee: small round letters, lowercase), a price or a percentage beside them;
 // a binary literal (0 and 1 85 % of it, or 60 % with a 0b literal in it: "mask = 0b1111…0000"); or one
 // two-letter syllable repeated (hahaha, OROROR). A token whose recognition collapsed (above) repeats
 // other letters: a, d, h, C ("oho aeaaaaaaeae aad", "APC CCEEEECEEEEC").
 {QString kept;QHash<QChar,int> exact;int letters=0,binary=0;
  for(const auto c:run)if(c.isLetterOrNumber()){kept+=c;if(c.isLetter()){++exact[c];++letters;}if(c=='0'||c=='1')++binary;}
  static const QRegularExpression literal(QStringLiteral("0b[01]{16,}"));
  if(binary*100>=kept.size()*85||(binary*10>=kept.size()*6&&literal.match(run).hasMatch()))return false;
  QList<QPair<int,QChar>> ranked;for(auto it=exact.cbegin();it!=exact.cend();++it)ranked.append({it.value(),it.key()});
  std::sort(ranked.begin(),ranked.end(),[](const auto& a,const auto& b){return a.first>b.first||(a.first==b.first&&a.second<b.second);});
  QString top;int share=0;for(const auto& [count,c]:std::as_const(ranked)){if(share*100>=letters*85||top.size()==4)break;top+=c;share+=count;}
  if(letters*5>=kept.size()*4&&share*100>=letters*85)for(const auto& set:{QStringLiteral("IlLiT|EFtfjJ"),QStringLiteral("ceosnmruvwt")})
   if(std::all_of(top.cbegin(),top.cend(),[&](QChar c){return set.contains(c);}))return false;
  const auto lower=kept.toLower();qsizetype alternating=0;
  for(qsizetype i=2;i<lower.size();++i)if(lower.at(i)==lower.at(i-2)&&lower.at(i)!=lower.at(i-1))++alternating;
  if(alternating*10>=(lower.size()-2)*8)return false;}
 QHash<QChar,int> counts=other;for(int i=0;i<128;++i)if(ascii[size_t(i)])counts.insert(QChar(i),ascii[size_t(i)]);
 // #1895: but a run almost all of mask characters (x or 0, nine in ten) is a placeholder, not a token: see placeholder().
 for(const QChar mask:{QChar('x'),QChar('0')})if(counts.value(mask)*10>=characters*9)return false;
 // ...or one that holds twenty x in a row, which no key does (a placeholder before prose)...
 {static const QRegularExpression xs(QStringLiteral("[xX]{20}"));if(xs.match(run).hasMatch())return false;}
 // ...or one after a prefix: the part after the last separator (sk_live_XXXX…) at least 16
 // characters, nine in ten of one mask character.
 {qsizetype cut=-1;for(const QChar c:{QChar('_'),QChar('-'),QChar('.'),QChar('='),QChar(':')})cut=qMax(cut,run.lastIndexOf(c));
  const auto tail=run.mid(cut+1);
  if(cut>=0&&tail.size()>=16)for(const QChar mask:{QChar('x'),QChar('0')})if(tail.count(mask,Qt::CaseInsensitive)*10>=tail.size()*9)return false;}
 // A Twitter bearer token's own start, even cut short beside a button ("AAAAAAAAAAAAAAAAA…  Regenerate"),
 // after the mask checks above, so a masked one ("AAAA…xxxx") stays visible.
 {static const QRegularExpression bearer(QStringLiteral("A{16}"));if(bearer.match(run).hasMatch())return true;}
 QList<int> sizes=counts.values();std::sort(sizes.begin(),sizes.end(),std::greater<int>());
 int top=0;for(int i=0;i<qMin(3,int(sizes.size()));++i)top+=sizes.at(i);
 return top*100>=characters*85&&sizes.first()*5>=characters*4;
}
constexpr std::array digestLabels{QLatin1String("sha"),QLatin1String("md5"),QLatin1String("digest"),QLatin1String("hash"),QLatin1String("checksum"),QLatin1String("fingerprint"),QLatin1String("integrity")};
// #2877: where the value starts in a run's first word, after a label read into it ("private:3wTb…"), or 0. A digest's
// label is no such label, so its colon rules the run out: an SSH key's fingerprint (SHA256:…) is public. Neither is a
// label that is a word of its own ("payload:"), which stays visible, nor a URL's scheme, a host before its port
// ("localhost:3000/…") or a data: URI's start.
int valueStart(const QString& word) {
 const auto colon=word.indexOf(':');
 if(colon<2||colon>24||colon+1>=word.size()||!std::all_of(word.cbegin(),word.cbegin()+colon,[](QChar c){return (c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='_'||c=='-';}))return 0;
 static const QRegularExpression address(QStringLiteral("^(?://|\\d{2,5}/)"));
 if(address.match(word.sliced(colon+1)).hasMatch()||word.contains(QLatin1String(";base64,")))return 0;
 const auto label=word.left(colon).toLower();
 return std::any_of(digestLabels.begin(),digestLabels.end(),[&](QLatin1String name){return label.contains(name);})?0:int(colon)+1;
}
bool base64Run(const QString& run) {
 if(run.size()<32)return false;
 int noise=0,changes=0,previous=-1;bool upper=false,lower=false,digit=false;
 for(const auto c:run){
  const int kind=c.isUpper()?0:c.isLower()?1:c.isDigit()?2:3;
  if(!tokenCharacter(c))++noise;
  upper=upper||kind==0;lower=lower||kind==1;digit=digit||kind==2;
  if(previous>=0&&kind!=previous)++changes;previous=kind;
 }
 // Not interface text run together, measured on recognized tokens and on
 // ordinary lines (#1428): random base64 is about 40 % capitals and 16 %
 // digits, base64 of text about 30 % capitals; real token runs kept at least
 // 25 % capitals, at most 31 % digits, under 30 % of their letters in lowercase
 // runs of five or more, and no dot, colon or comma. Short capitalized words
 // with numbers ("Team Alpha 3, Team Bravo 2") had at most 15 % capitals, a
 // hardware line ("2.6GHz 6-Core 32GB") 44 % digits and dots, prose 35 % and
 // more of its letters in long lowercase runs. A dot is allowed once in 80
 // characters, a dash once in 24.
 // Letters in lowercase runs of five or more ([a-z]{5,}), counted in one pass.
 qsizetype lowercase=0,current=0;
 for(qsizetype i=0;i<=run.size();++i){const bool lower=i<run.size()&&run.at(i)>='a'&&run.at(i)<='z';if(lower)++current;else{if(current>=5)lowercase+=current;current=0;}}
 const auto count=[&](auto test){return qsizetype(std::count_if(run.cbegin(),run.cend(),test));};
 const auto capitals=count([](QChar c){return c.isUpper();}),numerals=count([](QChar c){return c.isDigit();});
 const auto stops=count([](QChar c){return c=='.'||c==':'||c==',';}),dashes=count([](QChar c){return c=='-';});
 return noise*10<=run.size()&&upper&&lower&&digit&&changes*3>=run.size()&&lowercase*10<=run.size()*3
  &&capitals*5>=run.size()&&numerals*5<=run.size()*2&&stops*80<=run.size()&&dashes*24<=run.size();
}
// #1895: a masked or placeholder value, eight characters or more of X, x, *, •, 0 or O alone (one
// misread character in eight allowed), shows no secret.
bool placeholder(const QString& body) {
 static const QString mask=QStringLiteral("Xx*\u2022\u00B70O");
 if(body.size()<8)return false;
 const auto other=std::count_if(body.cbegin(),body.cend(),[](QChar c){return !mask.contains(c);});
 return other*8<=body.size();
}
// #1894: a masked secret shows a run of four or more of one mask character that no key uses
// (sk-proj-••••a1b2, glptt-7******130f6), or six or more X or x (Z4CP2X4yXXXXXXXXICC==): what is
// left is meant to be seen. A key's own alphabet can hold four X in a row (Sol on #1903).
bool masked(const QString& text) {
 static const QRegularExpression run(QStringLiteral("(X{6,}|x{6,}|\\*{4,}|\u2022{4,}|\u00B7{4,}|\u25CF{4,})"));
 return run.match(text).hasMatch();
}
// Known prefixes, tolerant of a lost or misread separator and of the usual
// letter confusions, followed by a run of the token alphabet; and the nominal
// length of the whole token, which bounds how far the mark extends. A prefix
// counts only at the start of a recognized word, and when its separator was
// lost, only where the body begins a word of its own ("ghp" "x8Fq…", not
// "ghost…"). A JSON web token needs a dot (or a comma read for one).
// exact: the kind has one length (an AWS key ID, a classic GitHub token, a fine-grained one,
// a Stripe webhook secret); the others vary, and their length is only a bound.
// hex: the body is lowercase hex (a DigitalOcean or Shopify token), so inside a word it needs a digit
// and a letter rather than a capital.
struct Prefix {QRegularExpression pattern;int length;bool boundary;bool dotted=false;bool exact=false;bool hex=false;};
const QList<Prefix>& prefixes() {
 static const QList<Prefix> list{
  // #2851: capitals that look like their small letters are read as those in small text (w for W, l for I).
  // #2825: its I read as T, or as T and I (AKTA…, AKTIA…, AKITA…): only in a word of a key ID's own length (see segmentMatches).
  // So is a dot read into one (AKIA.JFE3…).
  {QRegularExpression(R"((A[KA4][Il1|]A|AKT[Il1|]?A|AKITA|AS[Il1|]A|ABIA|ACCA|AGPA|AIDA|AIPA|ANPA|ANVA|APKA|AROA)()([A-Z0-9cijklmopsuvwxyz]{12,}|(?<=A[KS]IA)[A-Z0-9]{0,15}[.][A-Z0-9]{1,16}))"),20,false,false,true},
  {QRegularExpression(R"(([gaq]h[pousr])([_,.\-]?)([A-Za-z0-9]{24,}))"),40,true,false,true},
  {QRegularExpression(R"((github[_,.]?pat)([_,.]?)([A-Za-z0-9_]{20,}))"),93,true,false,true},
  // #1894: the l read as L, I or 1 ("g" "Lpat-…" in a dark editor). #2825: in glpat also as i, or as two of them
  // (gipat-, glipat-); the short kinds would then be words (gift-).
  // #3339: its l lost or read into the g (gpat-, dpat-), with a dot read into the body or not: only before what randomBody()
  // takes (see segmentMatches). #2825: g read as a in monospace fonts (alpat-, aLpat-), gated the same way.
  {QRegularExpression(R"((g[lLI1|](?:pat|dt|rt|ptt|ft|cbt|imt|oas|soat|agent)|[ga][lLiI1|]{1,2}pat|[gd]pat)((?:--|[-_.,]?))([A-Za-z0-9_-]{15,}|(?<=[gd]pat-)[A-Za-z0-9_-]{4,}[.][A-Za-z0-9_-]{8,}))"),26,true},
  // #2851: its first x read as X too, or twice (xXOxb-).
  // #2825: its o read as a, as a letter no token has or twice, and its second x as r or t; or tall x-height monospace fonts
  // reading xoxb as X0XD, XOXD, XOXbD, X0Oxb: only before the first long number (matched before [abposr] so bD takes the D).
  {QRegularExpression(R"(([xX]{1,2}[o0O]{1,2}[xX]{1,2}(?:b?[ABDPOSR](?=-{1,2}\d{9,}-)|[abposr])|x[oO0ax]{1,2}[xrt]b(?=-\d{9,}-))((?:--|[-_.,]?))([A-Za-z0-9-]{10,}))"),56,true},
  {QRegularExpression(R"((xapp)([-_.,]?)(\d[-_.,]?[A-Za-z0-9-]{10,}))"),100,true},
  // #1894: a publishable key (pk_live_, pk_test_) is public by design and stays visible.
  // #2825: the l of "live" lost or read twice (sk_ive_, sk_lLive_), a dot read into the body.
  {QRegularExpression(R"(((?:sk|rk)[_,.]?(?:live|test)|(?:sk|rk)_[lLI1|]{0,2}ive(?=_))([_,.]?)([A-Za-z0-9]{10,}|(?<=ive_)[A-Za-z0-9]{4,}[.][A-Za-z0-9]{8,}))"),40,true},
  {QRegularExpression(R"((whsec)([_,.]?)([A-Za-z0-9]{20,}))"),38,true,false,true},
  // #1894: more providers' distinctive prefixes, their shapes as gitleaks' default rules give them
  // (MIT, github.com/gitleaks/gitleaks), tolerant of a lost or misread separator as above.
  // OpenAI (sk-proj-, sk-svcacct-, sk-admin-) and Anthropic (sk-ant-api03-, sk-ant-admin01-).
  // #2825: i/0 confusions in api03 (ap103, api103, apid3, apid03) and doubled/em-dash hyphens.
  {QRegularExpression(R"((sk--?(?:proj|svcacct|admin|ant--?(?:ap[i1lI|]{1,2}(?:d\d{1,2}|\d\d)|admin\d\d)))((?:--|[-_.,]?))([A-Za-z0-9_-]{20,}))"),164,true},
  // Google API keys, Hugging Face, npm and PyPI tokens.
  // #2825: I read as l, 1, | or lI in monospace fonts (Alza…, AlIza…).
  {QRegularExpression(R"((A[Il1|]{1,2}za)()([A-Za-z0-9_-]{30,}))"),39,false,false,true},
  {QRegularExpression(R"((hf)([_,.]?)([A-Za-z0-9]{30,}))"),37,true,false,true},
  {QRegularExpression(R"((npm)([_,.]?)([A-Za-z0-9]{30,}))"),40,true,false,true},
  {QRegularExpression(R"((pypi)([-_.,]?)(AgEIcHlwaS5vcmc[A-Za-z0-9_-]{20,}))"),180,true},
  // SendGrid: SG. then two dotted parts.
  {QRegularExpression(R"((SG)([.,])([A-Za-z0-9_-]{16,}[.,][A-Za-z0-9_-]{20,}))"),69,true},
  // DigitalOcean (dop_v1_, doo_v1_, dor_v1_) and Shopify (shpat_, shpca_, shppa_, shpss_): hex bodies.
  {QRegularExpression(R"((do[opr][_,.]?v1)([_,.]?)([a-fA-F0-9]{40,}))"),71,true,false,true,true},
  {QRegularExpression(R"((shp(?:at|ca|pa|ss))([_,.]?)([a-fA-F0-9]{24,}))"),38,true,false,true,true},
  // Twilio API key SIDs (SK and 32 hex) and Mailgun keys (key- and 32 hex).
  {QRegularExpression(R"((SK)()([a-f0-9]{32}))"),34,false,false,true,true},
  {QRegularExpression(R"((key)(-)([a-f0-9]{32}))"),36,true,false,true,true},
  // Square access tokens, Docker Hub, Grafana, HashiCorp Vault, Postman, New Relic, Linear, Atlassian
  // and Sentry tokens.
  {QRegularExpression(R"((EAAA)()([A-Za-z0-9_-]{50,}))"),64,false},
  {QRegularExpression(R"((dckr[_,.]?pat)([_,.]?)([A-Za-z0-9_-]{20,}))"),36,true},
  {QRegularExpression(R"((gl(?:sa|c))([_,.]?)([A-Za-z0-9_+/=-]{30,}))"),46,true},
  {QRegularExpression(R"((hv[sbr])([.,])([A-Za-z0-9_-]{40,}))"),120,true},
  {QRegularExpression(R"((PMAK)(-)([a-fA-F0-9]{20,}-?[a-fA-F0-9]{20,}))"),64,true},
  {QRegularExpression(R"((NRAK)(-)([A-Z0-9]{20,}))"),31,true},
  {QRegularExpression(R"((lin[_,.]?api)([_,.]?)([A-Za-z0-9]{30,}))"),48,true},
  {QRegularExpression(R"((ATATT)()([A-Za-z0-9_=-]{40,}))"),192,false},
  {QRegularExpression(R"((sntry[su])([_,.]?)([A-Za-z0-9_=+/-]{30,}))"),100,true},
  // #1941: an age secret key (AGE-SECRET-KEY-1 and 58 characters of upper-case bech32) and a Tailscale
  // key (tskey-auth-, tskey-client-, tskey-api-…).
  {QRegularExpression(R"((AGE[-_.,]?SECRET[-_.,]?KEY[-_.,]?1)()([A-Z0-9]{50,}))"),74,false,false,true},
  {QRegularExpression(R"((tskey-(?:auth|client|api|scim|webhook))([-_.,]?)([A-Za-z0-9]{6,}-?[A-Za-z0-9]{16,}))"),72,true},
  // A JSON web token's header is base64url of "{"…", so it starts with eyJ.
  // #1875: a text caret just left of the token reads as a character joined before it
  // ("leyJhbGci…", "|eyJ…", "JeyJ…" in the corpus), or merged with its e into a k or b (kyJ…
  // behind a browser field's caret, byJ… behind Kate's); that reading is taken as the prefix
  // only before a whole "yJ", which no word holds.
  {QRegularExpression(R"(((?:[lI|1!jJ[{](?=eyJ))?ey[JjIl1)\]}|]|[kb]yJ)()([A-Za-z0-9_\-.,|!\]})]{24,}))"),400,false,true},
 };
 return list;
}
// Whether a word is a known prefix's head on its own ("AKIA", "ghp", "glpat"): the prefix pattern takes
// the whole word as its head before a body.
bool prefixHead(const QString& word) {
 for(const auto& prefix:prefixes()){
  const auto m=prefix.pattern.match(word+QString(48,'A')+QLatin1String(".AAAAAAAAAAAAAAAAAAAAAAAAAAAA"),0,QRegularExpression::NormalMatch,QRegularExpression::AnchorAtOffsetMatchOption);
  if(m.hasMatch()&&m.capturedLength(1)+m.capturedLength(2)>=word.size())return true;
 }
 return false;
}
// What a prefix can follow inside a word (#1820: KEY_ID=AKIA…, "AKIA…", https://ghp_…@host).
// Curly quotes too: an editor's string literal reads as "“AKIA…" (#1820).
const QString& keySeparators() {static const QString list=QStringLiteral("=:/@\"'([`\u201C\u201D\u2018\u2019\u00AB\u00BB");return list;}
// #2825: how many characters the key that `whole` ends in still misses: a kind of one length, its separator as written and at
// least eight characters of its body after it, or 0 ("ghp_koft7JctiSv28K" misses 22). A word that goes on after the body
// ("ghp_koft7JctiSv28K,") has ended its key.
int unfinishedKey(const QString& whole) {
 qsizetype from=whole.size();while(from>0&&!keySeparators().contains(whole.at(from-1)))--from;
 const auto word=whole.mid(from);
 if(!hasDigit(word))return 0;
 for(const auto& prefix:prefixes()){
  if(!prefix.exact||word.size()>=prefix.length)continue;
  const auto m=prefix.pattern.match(word+QString(96,'0'),0,QRegularExpression::NormalMatch,QRegularExpression::AnchorAtOffsetMatchOption);
  if(m.hasMatch()&&m.capturedEnd()>word.size()&&m.capturedLength(2)>0&&m.capturedLength(1)+m.capturedLength(2)+8<=word.size())return prefix.length-int(word.size());
 }
 return 0;
}
// heads (#1897): for each prefix, where its head (the pattern's first group) occurs in the segment's
// text or its bodies view, sorted; filled once per segment, so a prefix whose head is absent costs nothing.
// counts (#1897): running totals over the text of capitals, lowercase, digits, letters and digits, and
// characters that are not hex once recognition's confusions are mapped, so a window can be ruled out
// for the run tests in constant time before they read it.
struct Counts {QList<int> upper,lower,digit,alnum,nonHex,hexDigit;};
// pieces (#2112): running totals by piece of each piece's wordShape and of the clock and date pieces, so
// a part of a segment is judged in constant time. segmentMatches recurses on the rest of a part after
// each run it finds, and judging each part piece by piece cost a line's square.
struct PieceCounts {QList<int> odd,ordinary,spoken,secret,clock,date;};
struct Segment {QList<int> words;QString text;QList<int> starts;mutable QList<QList<int>> heads;mutable bool headsFound=false;mutable Counts counts;mutable PieceCounts pieces;};
void findHeads(const Segment& segment);
// A mark in a segment, by piece; a prefixed token also keeps where its prefix
// starts in the segment's text and its nominal length (0 for a hex or base64 run).
// payload: a JSON web token found by its payload, its header misread or on the line above.
// kind (#2134): the index of the prefix that found it, or -1 for a hex or base64 run; for false-alarm reports.
struct Found {int from=0;int to=0;int prefix=-1;int length=0;bool dotted=false;bool payload=false;int kind=-1;};
// The token segments of one line: maximal runs of token pieces, joined.
// #1895: a gap of more than six characters between two pieces ends a segment. Recognition splits a
// token with gaps of a word space, or a few characters where it dropped some (a JWT on the corpus:
// three and a third), while a table's label cell ("Git SHA", "AWS") sits a column away from its value
// (14 and 24 characters on Patrick's decoy page).
bool prefixHead(const QString& word);
// skip (#1940): words that are public by what the screen shows around them (publicWords()) end a
// segment as a word outside the token alphabet does.
QList<Segment> segments(const QList<int>& line,const QList<QString>& plain,const QList<RecognizedWord>& candidates,bool loose=false,const QSet<int>* skip=nullptr) {
 QList<Segment> out;Segment current;int reached=0;
 // #3329: a JSON web token that has begun in the segment: from its "eyJ" twelve characters or more, three of them capitals.
 // Its pieces' widths, letters and least height tell how wide a letter is. dot: the last one in the segment.
 struct Web {int from=-1,capitals=0,width=0,characters=0,height=0,dot=-1;} web;
 const auto webBegun=[&]{return web.from>=0&&current.text.size()-web.from>=12&&web.capitals>=3;};
 const auto secondBegun=[&]{const auto& t=current.text;return webBegun()&&web.dot>=web.from-1&&web.dot>=0&&web.dot+3<t.size()&&t.at(web.dot+1)=='e'&&t.at(web.dot+2)=='y'&&QStringLiteral("JjIl1)]}|[").contains(t.at(web.dot+3));};
 // #2825: a key of a known length that has begun in the segment, its separator as read. missing(): how many characters it
 // still lacks, once ten stand there with a digit, or with a capital and a small letter (or immediately after a distinctive
 // dashed OpenAI/Anthropic prefix such as "sk-proj" before a "-…" body piece).
 struct Known {int from=-1,body=0,length=0;bool dashed=false;} known;
 const auto missing=[&](const QString& nextWord={}){
  const int length=int(current.text.size())-known.from;
  if(known.from<0||length>=known.length)return 0;
  if(known.dashed&&length==known.body-known.from&&!nextWord.isEmpty()&&(nextWord.at(0)=='-'||nextWord.at(0)==QChar(0x2013)||nextWord.at(0)==QChar(0x2014)||nextWord.at(0)==QChar(0x2212)))return known.length-length;
  if(length<10)return 0;
  bool digit=false,upper=false,lower=false;
  for(int i=known.body;i<current.text.size();++i){const auto c=current.text.at(i);digit=digit||c.isDigit();upper=upper||c.isUpper();lower=lower||c.isLower();}
  return digit||(upper&&lower)?known.length-length:0;
 };
 const auto close=[&]{if(!current.words.isEmpty())out.append(current);current={};web={};known={};};
 // #2331: cap glyph width against box height so ultra-flat photo/ripple texture strips (e.g. 87x10 px
 // read as "eM") cannot inflate the gap threshold and glue distant fragments across hundreds of pixels.
 const auto glyph=[&](int w){
  const auto& r=candidates.at(w).rect;
  return qMin(double(r.width())/qMax<qsizetype>(1,plain.at(w).size()),1.5*qMax(1,r.height()));
 };
 for(const int index:line){
  // #2825: from the edge the segment reaches: recognition can give a token's piece a box that runs on under the next ones.
  int gap=current.words.isEmpty()?0:candidates.at(index).rect.left()-reached;
  // #3329: or one far too narrow for its letters. In a web token that piece reaches as far as its letters do elsewhere in it.
  if(gap>0&&webBegun()){
   const int previous=current.words.last();
   const auto& box=candidates.at(previous).rect;const auto size=plain.at(previous).size();
   const int others=web.characters-int(size);
   const double letter=qMin(others>0?double(web.width-box.width())/others:glyph(index),0.7*qMin(web.height,candidates.at(index).rect.height()));
   if(box.width()*4<3*letter*size)gap=qMin(gap,candidates.at(index).rect.left()-box.left()-int(letter*size));
  }
  // Inside a web token a third of a piece's characters may be misread ("ey|zdW1i0i]", "In®@."), but it is no word in brackets.
  // #2825: so may a piece of a key that has begun, when it is no longer than what the key lacks and no word.
  const auto misreadPiece=[&]{
   const auto& word=plain.at(index);const int lacks=missing(word);
   if(word.isEmpty()||(!webBegun()&&(lacks==0||word.size()>lacks+2))||gap>qMax(candidates.at(current.words.last()).rect.height(),candidates.at(index).rect.height()))return false;
   const bool alnum=std::any_of(word.cbegin(),word.cend(),[](QChar c){return c.isLetterOrNumber();});
   const auto noise=std::count_if(word.cbegin(),word.cend(),[&](QChar c){return !tokenCharacter(c)&&!(!webBegun()&&alnum&&(c==QChar(0x2013)||c==QChar(0x2014)||c==QChar(0x2212)));});
   const auto shape=wordShape(word);
   const bool dashStart=known.dashed&&int(current.text.size())==known.body&&!word.isEmpty()&&(word.at(0)=='-'||word.at(0)==QChar(0x2013)||word.at(0)==QChar(0x2014)||word.at(0)==QChar(0x2212));
   return noise*3<=word.size()+2&&std::none_of(word.cbegin(),word.cend(),[](QChar c){return c.isSpace();})&&(webBegun()?shape.odd>0||shape.ordinary<3:dashStart?shape.odd>0&&!shape.spoken:shape.odd>shape.ordinary);
  };
  const bool piece=tokenPiece(plain.at(index),loose);
  if((skip&&skip->contains(index))||!(piece||misreadPiece())){close();continue;}
  if(!current.words.isEmpty()){
   const int previous=current.words.last();
   // After a plain label word (letters alone, AWS, Key) three characters already part it from a
   // value; between token pieces six (Sol on #1901).
   const auto& left=plain.at(previous);
   // ...unless it is a key's own prefix, split from its body (AKIA, ghp; Sol on #1901).
   // A prefix head after a separator in the word counts too (ID:AKIA; #1914).
   const auto tail=left.mid(qMax(left.lastIndexOf(':'),left.lastIndexOf('='))+1);
   const bool label=left.size()<=12&&std::all_of(left.cbegin(),left.cend(),[](QChar c){return c.isLetter()||c==':';})&&!prefixHead(left)&&!(tail.size()<left.size()&&prefixHead(tail));
   // #2825: a key that isn't finished runs on over the hole recognition left in it, at most as wide as the characters it
   // still misses, to a piece that is no word. Variable-length sk-proj-/sk-ant- keys cap the hole at 12 characters and
   // skip short table labels ("S3").
   const auto runsOn=[&]{const auto rest=wordShape(plain.at(index));
    if(rest.odd<=rest.ordinary)return false;
    int lacks=missing(plain.at(index));
    if(known.dashed)lacks=plain.at(index).size()>=6?qMin(lacks,12):0;
    // A web token whose second part has begun has no fixed length: its hole is at most five line heights wide.
    const double unit=known.dashed?qMax(glyph(previous),glyph(index)):glyph(previous);
    return gap<=qMax(unfinishedKey(left),lacks)*unit||(plain.at(index).size()>=10&&gap<=5*qMax(candidates.at(previous).rect.height(),candidates.at(index).rect.height())&&secondBegun());};
   if(gap>(label?3:6)*qMax(glyph(previous),glyph(index))&&!runsOn()){close();if(!piece)continue;}
  }
  reached=current.words.isEmpty()?candidates.at(index).rect.right():qMax(reached,candidates.at(index).rect.right());
  if(web.from<0){
   static const QRegularExpression start(QStringLiteral("(?:^|[^A-Za-z0-9])((?:[lI|1!jJ[{](?=eyJ))?ey[JjIl1)\\]}|\\[]|[kb]yJ)"));
   if(const auto m=start.match(plain.at(index));m.hasMatch())web.from=int(current.text.size()+m.capturedStart(1));
  }
  {static const QRegularExpression start(QStringLiteral("(?:^|[^A-Za-z0-9])(?:(A[KS]IA)|([gaq]h[pousr]_)|([ga][lLiI1|]{1,2}pat[\u2013\u2014\u2212-]{1,2})|([xX]{1,2}[o0O]{1,2}[xX]{1,2}(?:[abposr]|b?[ABDPOSR])[\u2013\u2014\u2212-]{1,2})|([sr]k_(?:[lLI1|]{0,2}ive|test)_)|(sk[\u2013\u2014\u2212-]{1,2}(?:proj|svcacct|admin|ant[\u2013\u2014\u2212-]{1,2}(?:ap[i1lI|]{1,2}(?:d\\d{1,2}|\\d\\d)|admin\\d\\d))[\u2013\u2014\u2212-]{0,2})|(A[Il1|]{1,2}za)|(hf_))"));
   static const std::array<int,8> lengths{20,40,26,56,32,164,39,37};
   const auto checkKnown=[&](const QString& probe,int offset,int reachPast){
    if(const auto m=start.match(probe);m.hasMatch()){
     const int kind=m.lastCapturedIndex();
     if(offset+int(m.capturedEnd(kind))<=reachPast)return false;
     const int len=lengths.at(size_t(kind-1))+(kind==7?qMax(0,int(m.capturedLength(kind))-4):0);
     known={offset+int(m.capturedStart(kind)),offset+int(m.capturedEnd(kind)),len,kind==6};
     return true;
    }
    return false;
   };
   if(!checkKnown(plain.at(index),int(current.text.size()),int(current.text.size()))&&known.from<0&&!current.words.isEmpty()){
    int p=int(current.starts.size())-1;
    while(p>0&&int(current.text.size())-current.starts.at(p-1)<=16)--p;
    const int from=current.starts.at(p);
    checkKnown(current.text.mid(from)+plain.at(index),from,int(current.text.size()));
   }}
  if(web.from>=0){
   const auto& box=candidates.at(index).rect;const auto& word=plain.at(index);
   web.capitals+=int(std::count_if(word.cbegin()+qMax<qsizetype>(0,web.from-current.text.size()),word.cend(),[](QChar c){return c.isUpper();}));
   web.width+=box.width();web.characters+=int(plain.at(index).size());web.height=web.height>0?qMin(web.height,box.height()):box.height();
  }
  if(const auto dot=qMax(plain.at(index).lastIndexOf('.'),plain.at(index).lastIndexOf(','));dot>=0)web.dot=int(current.text.size()+dot);
  current.starts.append(int(current.text.size()));current.words.append(index);current.text+=plain.at(index);
 }
 close();return out;
}
int pieceAt(const Segment& segment,qsizetype offset) {
 const auto it=std::upper_bound(segment.starts.cbegin(),segment.starts.cend(),int(offset));
 return qMax(0,int(it-segment.starts.cbegin())-1);
}
bool pieceStart(const Segment& segment,int offset) {return std::binary_search(segment.starts.cbegin(),segment.starts.cend(),offset);}
// #1897: one combined pattern of every prefix's head, built once: its first group, read from the
// pattern (escapes and character classes skipped while counting brackets).
QString headOf(const QString& pattern) {
 int depth=0;bool inClass=false;
 for(qsizetype i=0;i<pattern.size();++i){
  const auto c=pattern.at(i);
  if(c=='\\'){++i;continue;}
  if(inClass){if(c==']')inClass=false;continue;}
  if(c=='[')inClass=true;
  else if(c=='(')++depth;
  else if(c==')'&&--depth==0)return pattern.mid(1,i-1);
 }
 return pattern;
}
// A subject made valid UTF-16 once (a lone surrogate becomes U+FFFD, the same length), so the many
// searches over it skip Qt's check of the whole string each time (Sol on #1902).
QString wholeText(QString text) {
 for(qsizetype k=0;k<text.size();++k){
  const bool paired=(text.at(k).isHighSurrogate()&&k+1<text.size()&&text.at(k+1).isLowSurrogate())||(text.at(k).isLowSurrogate()&&k>0&&text.at(k-1).isHighSurrogate());
  if(text.at(k).isSurrogate()&&!paired)text[k]=QChar(QChar::ReplacementCharacter);
 }
 return text;
}
constexpr auto unchecked=QRegularExpression::DontCheckSubjectStringMatchOption;
bool isDashLike(QChar c) {return c==QChar(0x2013)||c==QChar(0x2014)||c==QChar(0x2212);}
// The segment's text as the prefix bodies read it: a "|" as l, any other misread character as x, and a slash between two
// letters or digits (#1839). When `dashes` is true (#2825), en-dash, em-dash and minus read as "-" for dashed prefixes.
QString bodiesOf(const QString& text,bool dashes=false) {
 QString bodies=text;
 // #2825: or right after a key's own beginning ("glpat-/kEHW…").
 const auto beginning=[&](qsizetype i){
  if(text.at(i-1)!='-'&&text.at(i-1)!='_')return false;
  qsizetype from=i-1;while(from>0&&i-from<16&&!keySeparators().contains(text.at(from-1)))--from;
  static const QRegularExpression head(QStringLiteral("(?:g[lLiI1|]{1,2}pat-|[gaq]h[pousr]_|[xX][o0O][xX][abposr]-|[sr]k_(?:live|test)_)$"));
  return head.match(text.mid(from,i-from)).hasMatch();
 };
 for(qsizetype i=0;i<bodies.size();++i){
  auto& c=bodies[i];
  // An l is read as "|" in large text ("g|pat-…").
  if(c=='|')c='l';
  else if(dashes&&isDashLike(c))c='-';
  else if(!tokenCharacter(c))c='x';
  else if(c=='/'&&i>0&&i+1<text.size()&&text.at(i+1).isLetterOrNumber()&&(text.at(i-1).isLetterOrNumber()||beginning(i)))c='x';
 }
 return bodies;
}
// #3339: whether the 20 characters from `at` on (a GitLab token's body), or those up to `limit`, are random ones: a capital, a
// small letter and a digit, six changes between these or more, and in the words they touch two in three or more outside
// ordinary words ("3bfuAm" "BrvY2Mm" "RhdSAvf", not "home" "Visits" "Monday" "14"). With a word recognition wasn't sure of
// among them, a digit may have been read as a letter ("5" as "S"): eight changes do then, and where no confidence is known.
bool randomBody(const Segment& segment,int at,int limit,const QList<RecognizedWord>* candidates,bool hasConfidence) {
 const int stop=qMin(limit,at+20);
 int count=0,changes=0,previous=-1,odd=0,ordinary=0;std::array<bool,3> kinds{};bool unsure=!hasConfidence;
 for(int piece=pieceAt(segment,at);piece<segment.starts.size()&&segment.starts.at(piece)<stop;++piece){
  const int from=qMax(at,segment.starts.at(piece)),to=piece+1<segment.starts.size()?qMin(stop,segment.starts.at(piece+1)):stop;
  const auto shape=wordShape(segment.text.mid(from,to-from));odd+=shape.odd;ordinary+=shape.ordinary;
  if(candidates)unsure=unsure||candidates->at(segment.words.at(piece)).confidence<60;
  for(int i=from;i<to;++i){
   const auto c=segment.text.at(i);const int kind=c.isUpper()?0:c.isLower()?1:c.isDigit()?2:-1;
   if(kind<0)continue;
   ++count;kinds[size_t(kind)]=true;if(previous>=0&&kind!=previous)++changes;previous=kind;
  }
 }
 return count>=15&&kinds[0]&&kinds[1]&&(kinds[2]?changes>=6:unsure&&changes>=8)&&odd>=2*ordinary;
}
void findHeads(const Segment& segment) {
 if(segment.headsFound)return;
 segment.headsFound=true;
 const auto& list=prefixes();
 static const QRegularExpression combined=[&]{
  QStringList parts;for(const auto& prefix:list)parts.append(QLatin1Char('(')+headOf(prefix.pattern.pattern())+QLatin1Char(')'));
  return QRegularExpression(parts.join('|'));
 }();
 // A combined pattern that does not compile filters nothing: every prefix is then searched.
 if(!combined.isValid()||combined.captureCount()!=list.size())return;
 segment.heads=QList<QList<int>>(list.size());
 // Each prefix's head alone, to test every head at a place the combined pattern found one: where
 // two heads start together (glcbt and glc), the first alternative must not hide the other.
 static const QList<QRegularExpression> each=[&]{QList<QRegularExpression> out;for(const auto& prefix:list)out.append(QRegularExpression(headOf(prefix.pattern.pattern())));return out;}();
 const auto text=wholeText(segment.text);const auto bodies=wholeText(bodiesOf(segment.text));
 QList<const QString*> subjects{&text,&bodies};QString dashedBodies;
 if(std::any_of(segment.text.cbegin(),segment.text.cend(),isDashLike)){dashedBodies=wholeText(bodiesOf(segment.text,true));subjects.append(&dashedBodies);}
 for(const QString* subject:subjects){
  // Every start, overlapping heads too: a match moves the search on by one character.
  for(qsizetype at=0;at<subject->size();){
   const auto m=combined.match(*subject,at,QRegularExpression::NormalMatch,unchecked);if(!m.hasMatch())break;
   const auto start=m.capturedStart();
   for(int i=0;i<list.size();++i)if(each.at(i).match(*subject,start,QRegularExpression::NormalMatch,QRegularExpression::AnchorAtOffsetMatchOption|unchecked).hasMatch())segment.heads[i].append(int(start));
   at=start+1;
  }
 }
 for(auto& positions:segment.heads){std::sort(positions.begin(),positions.end());positions.erase(std::unique(positions.begin(),positions.end()),positions.end());}
}
// Marks found in one segment: prefixed tokens first, then the longest hex or
// base64 run of whole pieces, then whatever is left either side of it.
void segmentMatches(const Segment& segment,int first,int last,QList<Found>& found,const QList<RecognizedWord>* candidates=nullptr,bool hasConfidence=false) {
 if(first>last)return;
 const auto text=segment.text.mid(segment.starts.at(first),(last+1<segment.starts.size()?segment.starts.at(last+1):segment.text.size())-segment.starts.at(first));
 // A misread character inside a body reads as a letter for the body's sake,
 // and so does a slash between two letters or digits (#1839: putgd-ocr read
 // the J of "h J9kL" as "/" in Noto Sans and Liberation Serif at 9 and 10 px).
 const int base=segment.starts.at(first);
 findHeads(segment);
 // Built only once a prefix's head is in range: most parts of a long line have none.
 QString checkedText,bodies,dashedBodies;bool views=false;bool hasDash=false;
 for(int index=0;index<prefixes().size();++index){
  const auto& prefix=prefixes().at(index);
  // #1897: only a prefix whose head occurs in this part of the segment is searched for.
  if(!segment.heads.isEmpty()){
   const auto& at=segment.heads.at(index);
   const auto it=std::lower_bound(at.cbegin(),at.cend(),base);
   if(it==at.cend()||*it>=base+text.size())continue;
  }
  if(!views){
   checkedText=wholeText(text);bodies=wholeText(bodiesOf(text));
   hasDash=std::any_of(text.cbegin(),text.cend(),isDashLike);
   if(hasDash)dashedBodies=wholeText(bodiesOf(text,true));
   views=true;
  }
  // Each start is tried in turn: a rejected candidate ("gho" in "ghost…") must not swallow a real
  // prefix inside its body, so the search resumes one character after it.
  static const QRegularExpression second(QStringLiteral("[.,]ey[JjIl1)\\]}|\\[]"));
  const auto search=[&](const QString& subject,bool misread){
  for(qsizetype next=0;next<subject.size();){
   const auto candidate=prefix.pattern.match(subject,next,QRegularExpression::NormalMatch,unchecked);
   if(!candidate.hasMatch())break;
   next=candidate.capturedStart()+1;
   if(misread&&!second.match(candidate.captured(3),0,QRegularExpression::NormalMatch,unchecked).hasMatch())continue;
   // A prefix starts a piece, or follows a separator inside one.
   const int at=base+int(candidate.capturedStart());
   const bool afterSeparator=!pieceStart(segment,at);
   // #1940: an AWS key ID's prefix read across two words (recognition splits "AK" "IA…" often) is a key,
   // except a card receipt's label and value: the word "AID" alone, then a card AID as printed and a
   // body half 0, 1, 8 and 9 ("AID" "A0000000031010" joined into AIDA…).
   if(index==0&&pieceAt(segment,at)!=pieceAt(segment,at+int(candidate.capturedLength(1))-1)&&[&]{const int p=pieceAt(segment,at);const int e=p+1<segment.starts.size()?segment.starts.at(p+1):int(segment.text.size());if(segment.text.mid(segment.starts.at(p),e-segment.starts.at(p))!=QLatin1String("AID"))return false;
    // ...and the next word a card AID as printed: A, then digits (0 as read: O, Q, D) and nothing else.
    static const QRegularExpression aid(QStringLiteral("^A[0-9OQD]{9,31}$"));
    const int q=p+1;if(q>=segment.starts.size())return false;
    const int f=q+1<segment.starts.size()?segment.starts.at(q+1):int(segment.text.size());
    return aid.match(segment.text.mid(segment.starts.at(q),f-segment.starts.at(q))).hasMatch();}()){
    const auto body=candidate.captured(3).left(16);
    if(std::count_if(body.cbegin(),body.cend(),[](QChar c){return c=='0'||c=='1'||c=='8'||c=='9';})*2>=body.size())continue;
   }
   // #1971: nor is a row of upper-case words after one that reads as the prefix ("US" "ASIA" "EUR"
   // "BONDS" "OIL" "GOLD", a market page's tabs): a body with no digit in its first 16 characters,
   // across three words or more, each an ordinary word (see wordShape). A key ID's body is 16 random
   // characters of A to Z and 2 to 7. #1975: the same for every prefix whose separator was lost: a
   // sentence after the word ("npm tokens that bypass 2FA are…", npm's own banner) is no token. A
   // separator read as written ("npm_" then the body) keeps it a token (Sol S1 on #1976).
   if(index==0||candidate.capturedLength(2)==0){
    const int bodyAt=base+int(candidate.capturedStart(3));const auto body=candidate.captured(3).left(16);
    const int from=pieceAt(segment,bodyAt),to=pieceAt(segment,bodyAt+int(body.size())-1);
    const auto pieceText=[&](int p){const int e=p+1<segment.starts.size()?segment.starts.at(p+1):int(segment.text.size());return segment.text.mid(segment.starts.at(p),e-segment.starts.at(p));};
    bool words=to-from>=2&&!hasDigit(body);
    for(int p=from;words&&p<=to;++p)words=wordShape(pieceText(p)).odd==0;
    if(words)continue;
   }
   // #1875: a JSON web token's payload starts with eyJ after the header's dot, so a token whose
   // header recognition misread past the prefix ("|eyfhbGci….eyJzdWIi…") is found by its payload.
   const bool payload=prefix.dotted&&at>0&&(segment.text.at(at-1)=='.'||segment.text.at(at-1)==',');
   // #1941: a diff's sign at the start of a piece ("-AKIA…", "+ghp_…", "{+AKIA…+}", "[-…-]").
   const bool diffSign=at>0&&((pieceStart(segment,at-1)&&(segment.text.at(at-1)=='+'||segment.text.at(at-1)=='-'))
    ||(at>1&&pieceStart(segment,at-2)&&(segment.text.mid(at-2,2)==QLatin1String("{+")||segment.text.mid(at-2,2)==QLatin1String("[-"))));
   // A label read into the token's word ("Refxoxb-…"), only where nothing but a key fits: one capitalized word before
   // the prefix, the prefix's own separator as read, and a body that changes between capitals, small letters and
   // digits six times or more ("Frisk_test_Case12345" changes twice).
   const auto labelled=[&]{
    if(!afterSeparator||candidate.capturedLength(2)==0)return false;
    // #2825: or any word before a Slack token's two long numbers or a GitLab token's random body ("usexoxb-…", "earerglpat-…").
    static const QRegularExpression letters(QStringLiteral("^[A-Za-z]{2,12}$")),numbers(QStringLiteral("^\\d{9,}-\\d{9,}-"));
    if(letters.match(segment.text.mid(segment.starts.at(pieceAt(segment,at)),at-segment.starts.at(pieceAt(segment,at)))).hasMatch()
     &&(numbers.match(candidate.captured(3)).hasMatch()||(candidate.captured(1).startsWith(QLatin1Char('g'))&&candidate.captured(1).endsWith(QLatin1String("lpat"))&&randomBody(segment,base+int(candidate.capturedStart(3)),base+int(text.size()),candidates,hasConfidence))))return true;
    static const QRegularExpression word(QStringLiteral("^[A-Z][a-z]{1,11}$"));
    const int piece=segment.starts.at(pieceAt(segment,at));
    if(!word.match(segment.text.mid(piece,at-piece)).hasMatch())return false;
    // Counted in its own word: the body pattern runs on through the words after it ("…Report20261124" "Run" "All").
    const int bodyAt=base+int(candidate.capturedStart(3)),bodyPiece=pieceAt(segment,bodyAt);
    const int bodyEnd=bodyPiece+1<segment.starts.size()?segment.starts.at(bodyPiece+1):int(segment.text.size());
    int changes=0,previous=-1;
    for(const auto c:candidate.captured(3).left(bodyEnd-bodyAt)){const int kind=c.isUpper()?0:c.isLower()?1:c.isDigit()?2:-1;if(kind<0)continue;if(previous>=0&&kind!=previous)++changes;previous=kind;}
    return changes>=6;
   };
   if(afterSeparator&&!payload&&!diffSign&&!(at>0&&keySeparators().contains(segment.text.at(at-1)))&&!labelled())continue;
   // Inside a word, a token's body has a digit and a capital, as real keys do; a URL slug
   // (/glagent-installation-guide, “glagent-installation-guide-v2”) has neither or only a digit.
   // So does a JSON web token read with a stray character before it, which shares a word with
   // the prefix and two more characters ("ley" "January" is two words).
   const bool stray=prefix.dotted&&!candidate.captured(1).startsWith(QLatin1String("ey"));
   if(stray&&pieceAt(segment,at+int(candidate.capturedLength(1))+1)!=pieceAt(segment,at))continue;
   if((afterSeparator&&!diffSign)||stray){const auto body=candidate.captured(3);if(!hasDigit(body)||std::none_of(body.cbegin(),body.cend(),[&](QChar c){return prefix.hex?c.isLetter():c.isUpper();}))continue;}
   // And both read as a JWT part up to the next dot: base64url of JSON, at least 12 characters,
   // a fifth of them capitals and few long lowercase runs, not a dotted name ("archive.eyJanuary2026.pdf").
   if((payload&&afterSeparator)||stray){
    const auto body=candidate.captured(3);const auto part=body.left(body.indexOf(QRegularExpression(QStringLiteral("[.,]"))));
    static const QRegularExpression words(QStringLiteral("[a-z]{5,}"));
    qsizetype lowercase=0;for(auto it=words.globalMatch(part);it.hasNext();)lowercase+=it.next().capturedLength();
    if(part.size()<12||std::count_if(part.cbegin(),part.cend(),[](QChar c){return c.isUpper();})*5<part.size()||lowercase*10>part.size()*3)continue;
   }
   // #2825: "glpat" is no word, so its body may follow it without a separator when it is random ("glpatJSULW140ev…").
   if(prefix.boundary&&candidate.capturedLength(2)==0&&!pieceStart(segment,base+int(candidate.capturedStart(3)))
    &&!(candidate.captured(1).startsWith(QLatin1Char('g'))&&candidate.captured(1).endsWith(QLatin1String("lpat"))&&randomBody(segment,base+int(candidate.capturedStart(3)),base+int(text.size()),candidates,hasConfidence)))continue;
   // #1895: a placeholder ("sk_live_XXXXXXXX…", "AKIAXXXXXXXXXXXXXXXX") is no secret: a body, up to the
   // kind's length, of mask characters alone.
   // A kind of one length is judged on its body up to that length (a word can run on past it); any
   // other on its whole body, so an unmasked tail keeps it a key (Sol on #1901).
   {const auto body=candidate.captured(3);
    // ...and never past the piece it starts in: the body pattern runs on through the words joined
    // after it ("…XXXX" "was" "a" "redacted" "example"; Sol on #1901).
    const int bodyAt=base+int(candidate.capturedStart(3)),piece=pieceAt(segment,bodyAt);
    const int pieceEnd=piece+1<segment.starts.size()?segment.starts.at(piece+1):int(segment.text.size());
    const auto own=body.left(qMax(0,pieceEnd-bodyAt));
    const auto judged=prefix.exact?own.left(qMax(8,prefix.length-int(candidate.capturedLength(1)+candidate.capturedLength(2)))):own;
    if(placeholder(judged)||masked(judged))continue;}
   if(prefix.dotted&&!candidate.captured(3).contains('.')&&!candidate.captured(3).contains(','))continue;
   // #3339: "gpat" and "gp" "at-" are also written in ordinary text ("the gp at-home visits").
   // #2825: "alpat-" / "aLpat-" (monospace g read as a) is gated the same way.
   const bool looseGitlab=candidate.captured(1)==QLatin1String("gpat")||candidate.captured(1)==QLatin1String("dpat")||(candidate.captured(1).startsWith(QLatin1Char('a'))&&candidate.captured(1).endsWith(QLatin1String("pat")));
   if(looseGitlab&&((candidate.captured(2)!=QLatin1String("-")&&candidate.captured(2)!=QLatin1String("--"))||!randomBody(segment,base+int(candidate.capturedStart(3)),base+int(text.size()),candidates,hasConfidence)))continue;
   // #2825: Google API key with I read as l/1/|/lI ("Alza…", "AlIza…") needs a random body (keeps "Alza Corporation reported 2023 earnings" readable).
   if(candidate.captured(1).endsWith(QLatin1String("za"))&&candidate.captured(1)!=QLatin1String("AIza")&&!randomBody(segment,base+int(candidate.capturedStart(3)),base+int(text.size()),candidates,hasConfidence))continue;
   // #2825: a dot read into a Stripe key's body stands inside a word or before a random one, not at a sentence's end
   // ("sk_live_test. Otherwise").
   if(candidate.captured(1).endsWith(QLatin1String("ive"))&&candidate.captured(3).contains('.')){
    const int after=base+int(candidate.capturedStart(3)+candidate.captured(3).indexOf('.'))+1,piece=pieceAt(segment,after);
    const auto shape=wordShape(segment.text.mid(after,(piece+1<segment.starts.size()?segment.starts.at(piece+1):int(segment.text.size()))-after));
    if(pieceStart(segment,after)&&shape.odd<=shape.ordinary)continue;
   }
   // #2825: with a dot read into it, a key ID is a word of its own that has its length besides the dot, a digit and four
   // different characters or more.
   if(index==0&&candidate.captured(3).contains('.')){
    const int piece=pieceAt(segment,at+int(candidate.capturedLength(1)));
    int stop=piece+1<segment.starts.size()?segment.starts.at(piece+1):int(segment.text.size());
    while(stop>at&&!segment.text.at(stop-1).isLetterOrNumber())--stop;
    const auto word=segment.text.mid(at,stop-at);
    if(word.size()!=prefix.length+1||base+int(candidate.capturedEnd(3))<stop||word.count('.')!=1||!hasDigit(word)||QSet<QChar>(word.cbegin()+4,word.cend()).size()<5)continue;
   }
   // #2825: AKTA… starts words too (Turkish and Swedish ones), so its word has to end where a key ID does. The character
   // a misreading adds or loses is allowed only with a digit, which a word doesn't have.
   if(index==0&&(candidate.captured(1).startsWith(QLatin1String("AKT"))||candidate.captured(1)==QLatin1String("AKITA"))){
    // A piece's end without the punctuation after it.
    const auto pieceEnd=[&](int p){int end=p+1<segment.starts.size()?segment.starts.at(p+1):int(segment.text.size());while(end>at&&!segment.text.at(end-1).isLetterOrNumber())--end;return end;};
    const int head=pieceAt(segment,at+int(candidate.capturedLength(1)));
    int stop=pieceEnd(head);const int length=prefix.length+int(candidate.capturedLength(1)-4);
    // #3328: cut into several words, it is a key ID when they have its length together, are capitals and digits alone (but for
    // punctuation after the last), stand closer than half the line's height, and at least one of them is no word or number.
    if(candidates&&stop-at<length){
     int odd=0,piece=pieceAt(segment,at);
     const auto add=[&](int p){
      const auto part=segment.text.mid(qMax(at,segment.starts.at(p)),pieceEnd(p)-qMax(at,segment.starts.at(p)));odd+=wordShape(part).odd;
      return !part.isEmpty()&&std::all_of(part.cbegin(),part.cend(),[](QChar c){return (c>='A'&&c<='Z')||(c>='0'&&c<='9');});
     };
     const auto beside=[&](int p){const auto &left=candidates->at(segment.words.at(p-1)).rect,&right=candidates->at(segment.words.at(p)).rect;return (right.left()-left.right()-1)*2<=qMin(left.height(),right.height());};
     bool fits=add(piece);
     while(fits&&pieceEnd(piece)-at<length&&piece<last&&pieceEnd(piece)==segment.starts.at(piece+1)&&beside(piece+1))fits=add(++piece);
     if(fits&&std::abs(pieceEnd(piece)-at-length)<=1&&odd>0&&hasDigit(segment.text.mid(at,pieceEnd(piece)-at)))stop=pieceEnd(piece);
    }
    const auto word=QStringView(segment.text).mid(at,stop-at);
    const bool digit=std::any_of(word.cbegin(),word.cend(),[](QChar c){return c.isDigit();});
    if(std::abs(stop-at-length)>(digit?1:0))continue;
    // A long name in capitals can have that length too (AKITAKATAGAWARVERSIDE), but not with four different letters at most.
    if(!digit&&candidate.captured(1)==QLatin1String("AKITA")&&QSet<QChar>(word.cbegin()+5,word.cend()).size()>4)continue;
   }
   return candidate;
  }
  return QRegularExpressionMatch();
  };
  auto match=search(prefix.dotted?checkedText:bodies,false);
  // #2825: monospace fonts can read a dashed token's hyphen as an em-dash, en-dash or minus ("sk—ant—…", "g Lpat—…").
  // Tried alongside the default bodies view so a dash inside a non-dashed key's body (AKIA…) never loses its match.
  if(!prefix.dotted&&hasDash){
   if(const auto other=search(dashedBodies,false);other.hasMatch()&&(!match.hasMatch()||other.capturedStart()<match.capturedStart()))match=other;
  }
  // #3329: a web token with other characters read into it ("InR5θ.", "Jub251In®.") is known by its second part's own "eyJ".
  if(prefix.dotted&&(!match.hasMatch()||match.capturedStart()>0)&&second.match(checkedText,0,QRegularExpression::NormalMatch,unchecked).hasMatch()){
   auto read=checkedText;for(qsizetype i=0;i<read.size();++i)if(auto& c=read[i];!tokenCharacter(c)&&!QStringLiteral("|!]})").contains(c)&&!((c=='{'||c=='[')&&QStringView(read).mid(i+1,3)==QLatin1String("eyJ")))c=c=='['&&i>1&&read.at(i-1)=='y'&&read.at(i-2)=='e'?']':'x';
   if(const auto other=search(read,true);other.hasMatch()&&(!match.hasMatch()||other.capturedStart()<match.capturedStart()))match=other;
  }
  if(!match.hasMatch())continue;
  const int start=pieceAt(segment,base+match.capturedStart());
  int end=start;
  if(prefix.exact){
   // A kind of one length ends there (#1839): its pieces are those that start before it has its
   // length, counted from the prefix (which can follow a label in its word, "KEY_ID=AKIA…"), and
   // a piece of one or two characters just past it, which a doubled character leaves. The body
   // pattern runs on through the words joined after a whole token ("ghp_…" "was" "leaked"), so
   // its end is not the token's; pieces after the core are kept or left out as words at a
   // segment's end.
   const int from=base+int(match.capturedStart());
   const int exactLength=prefix.length+(match.captured(1).endsWith(QLatin1String("za"))?qMax(0,int(match.capturedLength(1))-4):0);
   const auto size=[&](int piece){return (piece+1<segment.starts.size()?segment.starts.at(piece+1):int(segment.text.size()))-segment.starts.at(piece);};
   while(end<last){
    const int offset=segment.starts.at(end+1)-from;
    if(offset<exactLength||(offset<exactLength+2&&size(end+1)<=2))++end;else break;
   }
  }else{
   // Otherwise the pieces up to half again its usual length, and all the body pattern took.
   while(end<last&&segment.starts.at(end+1)-segment.starts.at(start)<prefix.length*3/2)++end;
   end=qMax(end,pieceAt(segment,base+match.capturedEnd()-1));
  }
  segmentMatches(segment,first,start-1,found,candidates,hasConfidence);const int at=base+int(match.capturedStart());
  const bool payload=prefix.dotted&&at>0&&(segment.text.at(at-1)=='.'||segment.text.at(at-1)==',');
  found.append({start,end,at,prefix.length,prefix.dotted,payload,index});segmentMatches(segment,end+1,last,found,candidates,hasConfidence);return;
 }
 // Runs of up to 256 characters are tried, so a long line costs little on the
 // interface thread; a longer blob passes on a part of it and is marked whole.
 // Necessary conditions of hexRun, base64Run and repeatedRun from the running totals: a window that
 // fails all three is not read.
 if(segment.counts.upper.isEmpty()){
  auto& c=segment.counts;const auto n=segment.text.size();
  for(auto* list:{&c.upper,&c.lower,&c.digit,&c.alnum,&c.nonHex,&c.hexDigit})list->fill(0,n+1);
  for(qsizetype i=0;i<n;++i){
   const auto ch=segment.text.at(i);const auto mapped=hexConfusions().value(ch,ch);
   const bool hex=(mapped>='0'&&mapped<='9')||(mapped>='a'&&mapped<='f')||(mapped>='A'&&mapped<='F');
   c.upper[i+1]=c.upper[i]+(ch.isUpper()?1:0);c.lower[i+1]=c.lower[i]+(ch.isLower()?1:0);c.digit[i+1]=c.digit[i]+(ch.isDigit()?1:0);
   c.alnum[i+1]=c.alnum[i]+(ch.isLetterOrNumber()?1:0);c.nonHex[i+1]=c.nonHex[i]+(hex?0:1);
   // hexRun counts digits after recognition's confusions (l, |, O… read as digits; Sol on #1902).
   c.hexDigit[i+1]=c.hexDigit[i]+(mapped>='0'&&mapped<='9'?1:0);
  }
 }
 const auto possible=[&](int from,int to,int valueFrom,int valueTo){
  const auto& c=segment.counts;const int size=to-from;
    const bool hex=size>=32&&(c.nonHex[to]-c.nonHex[from])*12<=size&&(c.hexDigit[to]-c.hexDigit[from])*5>=size;
  const auto base64=[&c](int a,int b){const int n=b-a,capitals=c.upper[b]-c.upper[a],numerals=c.digit[b]-c.digit[a];return n>=32&&capitals>0&&c.lower[b]>c.lower[a]&&numerals>0&&capitals*5>=n&&numerals*5<=n*2;};
  const bool repeated=(c.alnum[to]-c.alnum[from])>=24&&(c.alnum[to]-c.alnum[from])*10>=size*9;
  return hex||repeated||base64(from,to)||((valueFrom>from||valueTo<to)&&base64(valueFrom,valueTo));
 };
 // #1897: each piece looks only as far as 256 characters reach (the window's end moves on with it), so
 // a line of thousands of pieces costs about its length, not its square.
 int bestFirst=-1,bestLast=-1,bestLength=0;
 const auto endOf=[&](int j){return j+1<segment.starts.size()?segment.starts.at(j+1):int(segment.text.size());};
 if(segment.pieces.odd.isEmpty()){
  // Each piece's shape (interfaceText), and whether it is a clock time or a weekday or month name (#2084).
  static const QRegularExpression clock(QStringLiteral("^\\d{1,2}:\\d\\d(?::\\d\\d)?[,.]?$")),
   date(QStringLiteral("^(?:Mon|Tue|Wed|Thu|Fri|Sat|Sun|Jan|Mar|Apr|May|Jun|Jul|Aug|Sep|Oct|Nov)[,.]?$"));
  auto& c=segment.pieces;const auto n=segment.starts.size();
  for(auto* list:{&c.odd,&c.ordinary,&c.spoken,&c.secret,&c.clock,&c.date})list->fill(0,n+1);
  for(qsizetype p=0;p<n;++p){
   const auto piece=segment.text.mid(segment.starts.at(p),endOf(int(p))-segment.starts.at(p));
   const auto shape=wordShape(piece);const bool isClock=clock.match(piece).hasMatch();
   c.odd[p+1]=c.odd[p]+shape.odd;c.ordinary[p+1]=c.ordinary[p]+shape.ordinary;
   c.spoken[p+1]=c.spoken[p]+(shape.spoken?1:0);c.secret[p+1]=c.secret[p]+(shape.secret?1:0);
   c.clock[p+1]=c.clock[p]+(isClock?1:0);c.date[p+1]=c.date[p]+(!isClock&&date.match(piece).hasMatch()?1:0);
  }
 }
 const auto inPart=[&](const QList<int>& totals,int from,int to){return totals.at(to+1)-totals.at(from);};
 // #1971/#1972: a part of a segment joined from several words is interface text run together, and
 // no base64 run, when fewer than 20 of its characters lie outside ordinary words and numbers, at
 // least as many lie in them, one of them is a word of five letters or more, and none names a
 // secret or assigns a value: a drive's model between its size and name ("NVMe" "SSD" "512" "GB"
 // "SKHynix" "HFS512GD9TNI-L2B0B"), a video title. A token that recognition split keeps most of its
 // 32 characters or more in odd parts. Judged once on the whole part, so a window inside it can't
 // leave out the words that show what it is.
 const auto& c=segment.pieces;
 const bool interfaceText=first!=last&&inPart(c.odd,first,last)<20&&inPart(c.ordinary,first,last)>=inPart(c.odd,first,last)
  &&inPart(c.spoken,first,last)>0&&inPart(c.secret,first,last)==0;
 // #2084: a hex run takes no piece that is a clock time of its own beside a date's words: ps's start
 // time ("625799" "625287" "Sat" "Oct" "24" "01:26:36" "2026") is hex only through "Sat" and "Oct"
 // misread (5af, 0cf). The clock counts only when the part also holds a weekday or month name as a
 // piece of its own, which no hex piece is (Feb and Dec are hex letters, so not those; ps always shows
 // the weekday), so a hex secret recognition split around a clock-shaped
 // piece (and a year-shaped one) stays a run (Sol on #2090). A run beside the time is still tried
 // without it.
 const bool dated=inPart(c.date,first,last)>0;
 const auto clockIn=[&](int from,int to){return dated&&inPart(c.clock,from,to)>0;};
 // #2331: guard unprefixed key.run against overlapping photo-noise micro-fragments: six or more short
 // pieces averaging at most 4 characters (max piece <= 8) with at least two vertex-disjoint adjacent
 // heavy horizontal box overlaps (more than half of the narrower box) and low confidence (mean < 50,
 // or no confidence). Requiring disjoint adjacent pairs guarantees no single oversized OCR box (first,
 // interior, or last) can contribute more than one overlap or suppress a fragmented key; known-prefix
 // detection runs earlier, and regularly spaced faint fragmented keys have no overlaps.
 const auto noisyRun=[&](int fromPiece,int toPiece){
  if(!candidates)return false;
  const int count=toPiece-fromPiece+1;
  if(count<6)return false;
  const int chars=endOf(toPiece)-segment.starts.at(fromPiece);
  if(chars>count*4)return false;
  int heavyOverlaps=0,maxPiece=0,confSum=0,used=fromPiece-1;
  for(int p=fromPiece;p<=toPiece;++p){
   maxPiece=qMax(maxPiece,endOf(p)-segment.starts.at(p));
   confSum+=candidates->at(segment.words.at(p)).confidence;
   if(p-1>used){
    const auto& prev=candidates->at(segment.words.at(p-1)).rect;
    const auto& cur=candidates->at(segment.words.at(p)).rect;
    const int overlap=qMin(prev.right(),cur.right())-qMax(prev.left(),cur.left())+1;
    const int minWidth=qMin(prev.width(),cur.width());
    if(overlap>0&&minWidth>0&&overlap*2>minWidth){++heavyOverlaps;used=p;}
   }
  }
  return heavyOverlaps>=2&&maxPiece<=8&&(!hasConfidence||confSum<count*50);
 };
 int reach=first;
 for(int i=first;i<=last;++i){
  reach=qMax(reach,i);
  while(reach<last&&endOf(reach+1)-segment.starts.at(i)<=256)++reach;
  const int valueFrom=segment.starts.at(i)+valueStart(segment.text.mid(segment.starts.at(i),endOf(i)-segment.starts.at(i)));
  for(int j=reach;j>=i;--j){
  const int from=segment.starts.at(i),to=endOf(j);
  if(to-from>256&&j>i)continue;
  // No run test passes under 24 characters (a repeated run's least), and none beats the best so far.
  if(to-from<=bestLength||to-from<24)break;
  // #2877: nor is the punctuation of the sentence or list a value ends in part of it ("H1Kj…Lb0,"). Label and
  // punctuation are left out of the base64 test alone (the mark covers the whole word), and only from a value of key
  // characters, so a line of code that ends in a comma is judged as it stands.
  int valueTo=to;
  for(int cut=0;cut<4&&valueTo-valueFrom>32&&QLatin1String(".,:").contains(segment.text.at(valueTo-1));++cut)--valueTo;
  if(!possible(from,to,valueFrom,valueTo))continue;
  const auto run=segment.text.mid(from,to-from);
  const auto keyValue=[&](int a,int b){if(a==from&&b==to)return false;const auto value=segment.text.mid(a,b-a);return std::all_of(value.cbegin(),value.cend(),tokenCharacter)&&base64Run(value);};
  if(((hexRun(run)&&!clockIn(i,j))||((base64Run(run)||keyValue(valueFrom,valueTo))&&!interfaceText)||repeatedRun(run))&&!noisyRun(i,j)){bestFirst=i;bestLast=j;bestLength=to-from;break;}
  }
 }
 if(bestFirst<0)return;
 // #2825: a known prefix read as a word of its own right before the run is the key's beginning ("xoxb" before a body the
 // prefix rule left to the run).
 if(bestFirst>first&&prefixHead(segment.text.mid(segment.starts.at(bestFirst-1),segment.starts.at(bestFirst)-segment.starts.at(bestFirst-1))))--bestFirst;
 segmentMatches(segment,first,bestFirst-1,found,candidates,hasConfidence);found.append({bestFirst,bestLast,-1,0});segmentMatches(segment,bestLast+1,last,found,candidates,hasConfidence);
}
bool otherMatch(const QList<int>& words,const QList<QString>& plain,const QList<RecognizedWord>& candidates,QSet<int>* cards=nullptr);
// #1894: a hex or base64 run that is public or no secret by its shape: a subresource integrity digest
// (sha512-…), an Ethereum address (0x and 40 hex; a private key has 64) or a Twilio account SID (AC and
// 32 hex, an identifier).
bool publicRun(const QString& run) {
 static const QRegularExpression shapes(QStringLiteral("(?:^|[^A-Za-z0-9])(?:sha(?:256|384|512)-[A-Za-z0-9+/]|0x[0-9a-fA-F]{40}(?![0-9a-fA-F])|AC[0-9a-f]{32}(?![0-9a-f]))"));
 if(shapes.match(run).hasMatch())return true;
 // #1940: from the run's start, or after a label's ":" or "=" there: a W3C traceparent (version, trace
 // ID, span ID and flags, nothing after them).
 static const QRegularExpression anchored(QStringLiteral("^(?:[A-Za-z_-]{1,24}[:=])?[\"']?0[0-9a-f]-[0-9a-f]{32}-[0-9a-f]{16}-0[0-9a-f][\"',;]*$"));
 return anchored.match(run).hasMatch();
}
// A JSON web token that carries no signature: its header decodes to JSON with "alg":"none" and its
// signature part is empty (Sol on #1903). Anything recognition garbled is no such token.
bool unsignedJwt(const QString& text) {
 // The token itself, out of its quotes and the punctuation or words after it (Sol on #1903).
 static const QRegularExpression span(QStringLiteral("ey[A-Za-z0-9_-]+\\.[A-Za-z0-9_-]*\\.[A-Za-z0-9_-]*"));
 const auto m=span.match(text);if(!m.hasMatch())return false;
 const auto parts=m.captured().split('.');
 if(parts.size()!=3||!parts.at(2).isEmpty())return false;
 // The header's own alg, top level, is "none".
 const auto header=QJsonDocument::fromJson(QByteArray::fromBase64(parts.at(0).toLatin1(),QByteArray::Base64UrlEncoding));
 return header.isObject()&&header.object().value(QLatin1String("alg")).toString().compare(QLatin1String("none"),Qt::CaseInsensitive)==0;
}
// Whether a line names a digest (a part of one of its words, split at anything but a letter or digit
// and at a lowercase-to-capital change, is a hash word) and no secret.
bool digestLine(const QList<int>& line,const QList<QString>& plain) {
 static const QSet<QString> hashes{"sha","sha1","sha224","sha256","sha384","sha512","md5","commit","digest","checksum","hash","etag","integrity","blake2b","blake3",
  // #1940: the checksum tools' own names (MD5sum: in an ISO's page, sha256sum in its command).
  "md5sum","sha1sum","sha224sum","sha256sum","sha384sum","sha512sum","shasum","b2sum","b3sum","cksum"};
 static const QSet<QString> secrets{"secret","key","token","password","passwd","passcode","passcodes","pwd","signing","private","hmac","auth","credential","credentials","apikey","api"};
 // A secret word counts inside a camelCase name too (clientSecret, clientAPISecret); a hash word only
 // as a word of its own, so a token's tail such as "shaB7m2…" is no label (Sol on #1901).
 static const QRegularExpression words(QStringLiteral("[^A-Za-z0-9]+")),camel(QStringLiteral("[^A-Za-z0-9]+|(?<=[a-z0-9])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])"));
 for(const int w:line)for(const auto& part:plain.at(w).split(camel,Qt::SkipEmptyParts))if(secrets.contains(part.toLower()))return false;
 bool hash=false;
 // A camelCase label in label position, ending in ":" or "=" (gitSha:, commitHash=), names a digest too.
 // ...with a value after it on the line, so a token's tail "shaB7m2QaK8V=" is no label.
 // The value after it must look like a digest: hex of 7 or more, or sha…, not an inline comment (#1914).
 static const QRegularExpression digestValue(QStringLiteral("^[\"']?(?:[0-9a-fA-F]{7,}|sha[0-9]*[-:])"));
 for(int i=0;i+1<line.size();++i){const auto& t=plain.at(line.at(i));if((t.endsWith(':')||t.endsWith('='))&&digestValue.match(plain.at(line.at(i+1))).hasMatch())for(const auto& part:t.split(camel,Qt::SkipEmptyParts))hash=hash||hashes.contains(part.toLower());}
 for(const int w:line)for(auto part:plain.at(w).split(words,Qt::SkipEmptyParts)){
  part=part.toLower();
  if(secrets.contains(part))return false;
  hash=hash||hashes.contains(part);
 }
 return hash;
}
// A name whose last part is one of these is a setting about a secret (see secretName()).
const QSet<QString>& settingWords() {
 static const QSet<QString> out{"ttl","length","len","min","max","timeout","expiry","expires","expiration","file","path","dir","enabled","enable","disabled","header","type","mode","count","id","name","user","username","host","port","size","prefix","format","version","field","rotation","policy","required","hint","days","age","lifetime","endpoint","url","uri","hash","algorithm","alg","strength","reset","manager","store","provider","source","env","var","label","placeholder","feature","features"};
 return out;
}
// Words that make KEY a secret (API_KEY). #1941: also a Wi-Fi network's key (WPA Key, Pre-shared Key, Network Key, Security
// Key) and a 2FA setup or recovery key. #3780: software/device license, product and activation keys.
const QSet<QString>& beforeKeyWords() {
 static const QSet<QString> out{"api","access","secret","private","signing","encryption","master","account","app","wpa","wpa2","wpa3","shared","preshared","network","wireless","security","wifi","setup","recovery","sdk","license","licence","product","activation"};
 return out;
}
// #1894: whether an assignment's name names a secret, by its parts (split at anything but a letter or
// digit and between a lowercase letter and a capital): TOKEN, SECRET, PASSWORD, PASSWD, PWD, PASS,
// PASSPHRASE, CREDENTIAL(S), DSN, APIKEY, or API, ACCESS, SECRET, PRIVATE, SIGNING, ENCRYPTION,
// MASTER or ACCOUNT before KEY, CLIENT or APP before SECRET, AUTH before TOKEN, and AUTHORIZATION. A
// name whose last part says it is a setting about the secret (PASSWORD_MIN_LENGTH, TOKEN_TTL,
// SECRET_FILE) is not, and nor is the shell's PWD.
// #2957: small type can read a letter of the name as a capital (wifi_pasSword, DB_PASsWORD, clientSeCret). So parts that
// spell one of the words below together, or that are the whole of one between separators, are that word. A digit in the
// place of its look-alike letter (API_T0KEN, pa55word) is that letter.
// #2991: so are i, l and 1 for each other in such a word (APl_KEY, AP1_KEY, credentia1s).
void repairSecretWords(QStringList& parts,qsizetype from) {
 static const QSet<QString> inside{"token","tokens","secret","secrets","password","passwords","passwd","passcode","passcodes","passphrase","credential","credentials"};
 // The words of settingWords() and beforeKeyWords() too, but not "id": a 1D is a size.
 static const auto alone=[]{QSet<QString> out{"key","keys","pass","pwd","psk","client","auth","public","publishable","apikey"};out|=settingWords();out|=beforeKeyWords();out.remove("id");return out;}();
 const auto shape=[](QString word){return word.replace('0','o').replace('1','l').replace('i','l').replace('5','s');};
 const auto shapes=[&](std::initializer_list<const QSet<QString>*> sets){QHash<QString,QString> out;for(const auto* set:sets)for(const auto& word:*set)out.insert(shape(word),word);return out;};
 static const auto anywhere=shapes({&inside}),segment=shapes({&alone});
 for(auto i=from;i<parts.size();++i)if(const auto word=anywhere.value(shape(parts.at(i)));!word.isEmpty())parts[i]=word;
 if(from>=parts.size())return;
 if(const auto word=segment.value(shape(parts.mid(from).join(QString())));!word.isEmpty()){parts.resize(from);parts.append(word);return;}
 for(auto i=from;i+1<parts.size();++i){
  auto word=parts.at(i);
  for(auto k=i+1;k<parts.size()&&word.size()<11;++k){
   word+=parts.at(k);
   if(const auto whole=anywhere.value(shape(word));!whole.isEmpty()){parts[i]=whole;parts.remove(i+1,k-i);break;}
  }
 }
}
bool secretName(const QString& name) {
 QStringList parts;QString part;qsizetype segment=0;
 for(qsizetype i=0;i<name.size();++i){
  const auto c=name.at(i);
  if(!c.isLetterOrNumber()){if(!part.isEmpty())parts.append(part.toLower());part.clear();repairSecretWords(parts,segment);segment=parts.size();continue;}
  // A lowercase-to-capital change, and an acronym's end before a word (APIKey, DBPassword; Sol on #1903).
  const bool acronymEnd=c.isUpper()&&i>0&&name.at(i-1).isUpper()&&i+1<name.size()&&name.at(i+1).isLower();
  if(((c.isUpper()&&i>0&&name.at(i-1).isLower())||acronymEnd)&&!part.isEmpty()){parts.append(part.toLower());part.clear();}
  part+=c;
 }
 if(!part.isEmpty())parts.append(part.toLower());
 repairSecretWords(parts,segment);
 if(parts.isEmpty())return false;
 if(settingWords().contains(parts.last()))return false;
 // A public value says so: NEXT_PUBLIC_…, MAPBOX_PUBLIC_TOKEN, PUBLISHABLE_KEY, PUBLIC_KEY; never a
 // password or a private one (PUBLIC_DB_PASSWORD; Sol on #1903).
 static const QSet<QString> privateParts{"password","passwords","passwd","passcode","passcodes","pwd","pass","passphrase","private","privatekey"};
 const bool privatePart=std::any_of(parts.cbegin(),parts.cend(),[](const QString& p){return privateParts.contains(p);});
 if(!privatePart&&(parts.contains(QLatin1String("public"))||parts.contains(QLatin1String("publishable"))))return false;
 if(parts.size()==1&&(parts.first()=="pwd"||parts.first()=="oldpwd"))return false;
 // #1941: a name glued to its program, one part ending in a secret word: PGPASSWORD, SSHPASS,
 // MYSQLPASSWORD, VAULTTOKEN. A word that only ends in "pass" (BYPASS, COMPASS) is not one.
 {static const QRegularExpression glued(QStringLiteral("^[a-z0-9]{2,}(?:password|passwd|passcode|passphrase|token|secret|apikey|pass)$"));
  static const QSet<QString> words{"bypass","compass","surpass","trespass","overpass","underpass","encompass","impass","morepass"};
  if(parts.size()==1&&glued.match(parts.first()).hasMatch()&&!words.contains(parts.first()))return true;}
 // #1941: psk (Wi-Fi), and Django's and PHP's session cookies.
 static const QSet<QString> alone{"token","tokens","secret","secrets","password","passwords","passwd","passcode","passcodes","pwd","pass","passphrase","pin","credential","credentials","dsn","apikey","privatekey","accesskey","secretkey","authtoken","authorization","psk","sessionid","csrftoken","phpsessid","jsessionid"};
 for(int i=0;i<parts.size();++i){
  if(alone.contains(parts.at(i)))return true;
  if(i+1<parts.size()&&parts.at(i+1)=="key"&&beforeKeyWords().contains(parts.at(i)))return true;
  if(i+1<parts.size()&&parts.at(i+1)=="secret"&&(parts.at(i)=="client"||parts.at(i)=="app"))return true;
  if(i+1<parts.size()&&parts.at(i+1)=="token"&&parts.at(i)=="auth")return true;
 }
 return false;
}
// The value of a secret-named assignment, quotes and a trailing comma or semicolon taken off, shows a
// secret unless it is empty or under four characters, digits alone, a placeholder (placeholder()), a
// reference to one (${…}, $(…), {{…}}, <…>, %…%, $NAME) or a word that is no secret (true, none,
// required…).
// Whether a name is a password's (a PIN too): its value may be digits alone.
bool passwordName(const QString& name) {
 const auto lower=name.toLower();
 return lower.contains(QLatin1String("pass"))||lower.contains(QLatin1String("pwd"))||lower.contains(QLatin1String("pin"))||lower.contains(QLatin1String("psk"));
}
// numeric: a value of digits alone counts (a password-family name, a URL's password; Sol on #1903).
// name (#1940): the setting's name, for the checks that only a setting's value takes; empty for a URL's
// password.
// declaration (#1940): the value follows a name and a ":" unquoted, as a type follows a field's name.
bool secretValue(QString value,bool numeric=false,const QString& name={},bool declaration=false) {
 // #1964: German and French quotes too, and the spaces French puts inside them ("« TODO »").
 static const QString quotes=QStringLiteral("\"'`“”‘’„«»‹› ");
 const bool quoted=!value.isEmpty()&&quotes.contains(value.front());
 while(!value.isEmpty()&&(quotes.contains(value.back())||value.back()==','||value.back()==';'))value.chop(1);
 while(!value.isEmpty()&&quotes.contains(value.front()))value.remove(0,1);
 if(value.size()<4||placeholder(value)||masked(value))return false;
 if(!numeric&&std::all_of(value.cbegin(),value.cend(),[](QChar c){return c.isDigit();}))return false;
 if(unsignedJwt(value))return false;
 // A reference names where the secret is kept: ${…}, $(…), {{…}}, <…>, %…%, $NAME, process.env.X,
 // os.environ[…], ENV['…'], getenv(…), a 1Password op:// or Vault reference, a cloud secret's ARN.
 static const QRegularExpression reference(QStringLiteral("^(?:\\$[({]|\\{\\{|<|%[A-Za-z_][A-Za-z0-9_]*%$|\\$[A-Za-z_][A-Za-z0-9_]*$|process\\.env\\b|os\\.environ|os\\.getenv|ENV\\[|(?:System\\.)?getenv\\(|env\\(|op://|vault:|arn:aws:)"),QRegularExpression::CaseInsensitiveOption);
 // ...unless a quoted literal follows as a fallback: os.Getenv("DB_PASSWORD")+"…", process.env.KEY||"…" (#1940 on #1952).
// A backslash escapes the character after it, or ends the literal when trimming took the quote it escaped.
 static const QRegularExpression fallback(QStringLiteral("(?:\\+|\\|\\||\\?\\?|\\bor\\b|,)\\s*(?:\"(?:[^\"\\\\]|\\\\.?){4,}(?:\"|$)|'(?:[^'\\\\]|\\\\.?){4,}(?:'|$)|`(?:[^`\\\\]|\\\\.?){4,}(?:`|$))"));
 if(reference.match(value).hasMatch()&&!fallback.match(value).hasMatch())return false;
 // #1940: a setting's value (never a URL's password) shows no secret when it is a whole call that reads
 // the secret by name from where it is kept, with nothing after it but error handling
 // (std::env::var("DB_PASSWORD")?;, os.Getenv("API_KEY"), never …unwrap_or("hunter2")), a type in a
 // declaration (api_key: Option<String>, password: string; never API_KEY=Bytes or "bytes"), or, for
 // a count of tokens a model reports (total_tokens: 12,450), an unquoted number with thousands separators.
 if(!name.isEmpty()&&!quoted){
  static const QRegularExpression code(QStringLiteral("^(?:(?:std::)?env::var(?:_os)?|os\\.(?:Getenv|LookupEnv)|Environment\\.GetEnvironmentVariable|ENV\\.fetch|Deno\\.env\\.get)\\([\"'][A-Za-z_][A-Za-z0-9_]*[\"']\\)(?:\\.unwrap\\(\\)|\\.expect\\([\"'][^\"']*[\"']\\))?[?;,)]*$|^import\\.meta\\.env\\.[A-Za-z_][A-Za-z0-9_]*[;,]?$"));
  if(code.match(value).hasMatch())return false;
  static const QRegularExpression type(QStringLiteral("^&?(?:'static )?(?:(?:Option|Optional|Vec|Box|Arc|Rc|Cow|Secret|SecretBox|Result|List|Mapping)<[A-Za-z0-9_&<>:', ]+>|String|str|string|bytes|Bytes|SecretString|SecretStr|QString|std::string|char\\*|int|number|bool|any|object)[?]?[,;]?$"));
  if(declaration&&type.match(value).hasMatch())return false;
  static const QRegularExpression thousands(QStringLiteral("^\\d{1,3}(?:,\\d{3})+$")),counted(QStringLiteral("(?i)^(?:[a-z0-9]+[_.-])*(?:total|prompt|completion|max|input|output|cached|reasoning)[_.-]?tokens$"));
  if(!numeric&&counted.match(name).hasMatch()&&thousands.match(value).hasMatch())return false;
 }
 // A URL with no password in it (redis://localhost:6379/0) is an address, not a secret; one with a
 // password is matched as a URL.
 // A URL with a key in its userinfo (a Sentry DSN, https://<key>@host/1) is a secret (acceptance on #1903).
 // ...but not a username alone (postgresql://reporting@localhost): the userinfo must look like a key, 12
 // characters or more with a digit.
 static const QRegularExpression address(QStringLiteral("^[A-Za-z][A-Za-z0-9+.-]{1,24}://(?!(?=[^\\s/?#@:]*\\d)[^\\s/?#@:]{12,}@)"));
 if(address.match(value).hasMatch())return false;
 static const QSet<QString> words{"true","false","null","none","nil","yes","no","on","off","required","optional","undefined","empty","unset","not set","not-set","redacted","hidden","secret","password","token","string","example","changeme"};
 if(words.contains(value.toLower()))return false;
 // A placeholder written out, made of filler words alone: YOUR_TOKEN_HERE, your-api-key-here,
 // not-a-real-token. One filler word inside a real value (H7-example-r9F4) does not make it one.
 static const QSet<QString> filler{"your","here","example","placeholder","changeme","dummy","fake","redacted","replace","insert","sample","not","a","real","the","my","api","key","token","secret","password","access","license","licence","product","activation","value","goes","put","this","will","work","test"};
 static const QSet<QString> marker{"your","here","example","placeholder","changeme","dummy","fake","redacted","replace","insert","sample"};
 const auto lower=value.toLower();
 {const auto parts=lower.split(QRegularExpression(QStringLiteral("[^a-z0-9]+")),Qt::SkipEmptyParts);
  const bool allFiller=!parts.isEmpty()&&std::all_of(parts.cbegin(),parts.cend(),[](const QString& p){return filler.contains(p);});
  const bool notReal=lower.contains(QLatin1String("not-a-real"))||lower.contains(QLatin1String("not_a_real"));
  if(allFiller&&(notReal||std::any_of(parts.cbegin(),parts.cend(),[](const QString& p){return marker.contains(p);})))return false;}
 // A publishable key is public by design.
 static const QRegularExpression publishable(QStringLiteral("^(?:pk[_.](?:live|test)_|pk\\.ey|sb_publishable_)"));
 if(publishable.match(value).hasMatch())return false;
 // A known prefix with far too short a body is a near miss, not a key (token='ghp_t37p9f').
 static const QRegularExpression nearMiss(QStringLiteral("^(?:gh[pousr]_|github_pat_|glpat-|xox[a-z]-|sk_live_|sk_test_|rk_live_|sk-(?:proj|ant|admin|svcacct)-?|AIza|AKIA|ASIA|hf_|npm_|dop_v1_|shpat_|SG\\.)"));
 if(nearMiss.match(value).hasMatch()&&value.size()<24)return false;
 return true;
}
const QList<QRegularExpression>& webhookPatterns() {
 static const QList<QRegularExpression> patterns{
  // The credential-bearing path whole: team, hook and secret (Sol on #1903).
  QRegularExpression(QStringLiteral("(?i)hooks[.,]?s[a-z1|]{1,3}ck[.,]?com/(?:services|workflows|triggers)/[A-Za-z0-9]{6,}/[A-Za-z0-9]{6,}/(?:[0-9]{6,}/)?[A-Za-z0-9]{12,}")),
  QRegularExpression(QStringLiteral("(?i)discord(?:app)?[.,]?com/api/webhooks/[0-9]{6,}/[A-Za-z0-9_-]{8,}")),
  QRegularExpression(QStringLiteral("(?i)webhook[.,]?office[.,]?com/webhookb2/[A-Za-z0-9@-]{8,}")),
  QRegularExpression(QStringLiteral("(?i)hooks[.,]?zapier[.,]?com/hooks/catch/[A-Za-z0-9]{3,}/[A-Za-z0-9]{3,}")),
  QRegularExpression(QStringLiteral("(?i)chat[.,]?googleapis[.,]?com/[^\\s?&]{0,200}[?&](?:[^\\s&]{0,100}&){0,16}(?:key|token)=[A-Za-z0-9_-]{8,}")),
  QRegularExpression(QStringLiteral("(?i)logic[.,]?azure[.,]?com[^\\s?&]{0,200}[?&](?:[^\\s&]{0,100}&){0,16}sig=[A-Za-z0-9_%-]{8,}")),
 };
 return patterns;
}
bool webhookCredentialsMasked(const QString& url) {
 static const QRegularExpression param(QStringLiteral("[?&](?:key|token|sig)=([^&\\s]+)"),QRegularExpression::CaseInsensitiveOption);
 QStringList credentials;for(auto p=param.globalMatch(url);p.hasNext();)credentials.append(p.next().captured(1));
 if(credentials.isEmpty()){const auto path=url.left(url.indexOf('?')<0?url.size():url.indexOf('?'));credentials.append(path.mid(path.lastIndexOf('/')+1));}
 static const QRegularExpression stars(QStringLiteral("[*\u2022]{4,}"));
 return std::all_of(credentials.cbegin(),credentials.cend(),[](const QString& c){return masked(c)||stars.match(c).hasMatch();});
}
// #1894: what a segment shows of a secret with no prefix of its own, as the pieces to cover:
//  - a URL that carries a password (scheme://user:password@…, the @ sometimes lost to recognition: a
//    password is anything but a port after the user's colon), from its scheme to the segment's end;
//  - a webhook URL whose holder can post with it (Slack, Discord, Microsoft Teams, Zapier, Google
//    Chat, Azure Logic Apps), likewise, and a Telegram bot token;
//  - a secret-named assignment: NAME=value or name: value in one piece covers that piece and what is
//    joined to it (recognition splits a value with no word space), "name:" or "name =" then a value
//    piece covers the value alone, and only when it ends the segment (so "Password: must be at least
//    8 characters" stays visible). Authorization's scheme word (Bearer, Basic…) stays visible.
// #3779: password query parameter names in web links (Zoom ?pwd=, meeting ?passcode=, ?password=,
// ?passwd=, ?pass=, ?passphrase=, ?pw=, ?pin=, compound names like meeting_pwd / room_passcode,
// and Microsoft Teams /meet/...?p=).
QStringList queryParamParts(const QString& rawName) {
 QStringList parts;QString part;
 for(qsizetype i=0;i<rawName.size();++i){
  const auto c=rawName.at(i);
  if(!c.isLetterOrNumber()){if(!part.isEmpty())parts.append(part.toLower());part.clear();continue;}
  const bool acronymEnd=c.isUpper()&&i>0&&rawName.at(i-1).isUpper()&&i+1<rawName.size()&&rawName.at(i+1).isLower();
  if(((c.isUpper()&&i>0&&rawName.at(i-1).isLower())||acronymEnd)&&!part.isEmpty()){parts.append(part.toLower());part.clear();}
  part+=c;
 }
 if(!part.isEmpty())parts.append(part.toLower());
 return parts;
}
bool urlPasswordParam(const QString& rawName,bool meetingContext=false) {
 const auto lower=rawName.toLower();
 static const QSet<QString> exact{"pwd","passcode","password","passwd","pass","passphrase","pw","pin"};
 if(exact.contains(lower))return true;
 if(meetingContext&&lower==QLatin1String("p"))return true;
 const auto parts=queryParamParts(rawName);
 if(parts.size()<2||settingWords().contains(parts.last()))return false;
 return std::any_of(parts.cbegin(),parts.cend(),[](const QString& p){return exact.contains(p);});
}
bool publicValue(const QString& raw);
bool urlPasswordValue(const QString& rawValue,const QString& rawName,bool meetingContext=false) {
 if(rawValue.size()<4||rawValue.size()>200)return false;
 // Never treat a filesystem path (PWD=/home/alice, ?pwd=/var/tmp, ?pwd=%2Fhome) as a meeting passcode.
 if(rawValue.startsWith('/')||rawValue.startsWith('~')||rawValue.startsWith(QLatin1String("%2f"),Qt::CaseInsensitive)
    ||rawValue.startsWith(QLatin1String("%5c"),Qt::CaseInsensitive)
    ||(rawValue.size()>=3&&rawValue.at(0).isLetter()&&rawValue.at(1)==':'&&(rawValue.at(2)=='/'||rawValue.at(2)=='\\')))return false;
 if(rawName==QLatin1String("PWD")&&rawValue.contains('/'))return false;
 const auto lower=rawName.toLower();
 const auto parts=queryParamParts(rawName);
 const bool isPin=lower==QLatin1String("pin")||parts.contains(QLatin1String("pin"));
 const bool allDigits=std::all_of(rawValue.cbegin(),rawValue.cend(),[](QChar c){return c.isDigit();});
 if(lower==QLatin1String("p")&&(!meetingContext||rawValue.size()<6||allDigits))return false;
 // For short/ambiguous parameter names (?pass=season, ?pw=1200, ?pin=home, ?map_pin=48.85,2.35), require code/password shape.
 if(lower==QLatin1String("pw")&&allDigits&&!meetingContext&&rawValue.size()<6)return false;
 if(isPin&&(rawValue.contains(',')||rawValue.contains('.')||!hasDigit(rawValue)))return false;
 if(lower==QLatin1String("pass")||lower==QLatin1String("pw")||lower==QLatin1String("p")){
  static const QRegularExpression plainWord(QStringLiteral("^[A-Za-z][a-z]{3,}$"));
  if(plainWord.match(rawValue).hasMatch())return false;
 }
 const bool allowNumeric=lower!=QLatin1String("p")&&(lower!=QLatin1String("pw")||meetingContext||rawValue.size()>=6);
 return secretValue(rawValue,allowNumeric)&&!publicValue(rawValue);
}
QList<QList<int>> structuralMatches(const Segment& segment,const QList<QString>& plain,const QList<RecognizedWord>& candidates,const QHash<int,QList<WordSpan>>& urlCovered={}) {
 QList<QList<int>> out;
 const int pieces=int(segment.words.size());
 const auto glyph=[&](int piece){const int w=segment.words.at(piece);return double(candidates.at(w).rect.width())/qMax<qsizetype>(1,plain.at(w).size());};
 // A piece joined to the one before with no word space: recognition's own split.
 const auto glued=[&](int piece){
  const auto& a=candidates.at(segment.words.at(piece-1)).rect;const auto& b=candidates.at(segment.words.at(piece)).rect;
  return b.left()-a.right()<=0.6*qMax(glyph(piece-1),glyph(piece));
 };
 const auto from=[&](int first,int last){QList<int> words;for(int i=first;i<=last;++i)words.append(segment.words.at(i));return words;};
 const auto pieceEnd=[&](int piece){return piece+1<pieces?segment.starts.at(piece+1):int(segment.text.size());};
 // URLs with a password, webhooks and bot tokens.
 static const QList<QRegularExpression> urls=[]{
  QList<QRegularExpression> list{
   QRegularExpression(QStringLiteral("(?i)(?:jdbc:)?(?:postgres(?:ql)?|mysql|mariadb|mongodb(?:\\+srv)?|rediss?|amqps?|mssql|sqlserver|oracle|db2|cockroachdb|clickhouse|cassandra|couchdb|neo4j(?:\\+s)?|bolt|nats|kafka|mqtts?|memcached|elasticsearch|snowflake|ftps?|sftp|smtps?|imaps?|pop3s?|ldaps?|https?|wss?|ssh|git|svn|socks5h?|proxy):/{1,2}[^\\s/:@\\[\\]]{0,64}:(?!(?=[0-9]{1,5}(?:[/?#,;\"'`)\\]>\u201D\u2019]|$))(?![^\\s/?#@]*@))[^\\s/@]*")),
  };
  list+=webhookPatterns();
  // A Sentry DSN: its key is the URL's userinfo (https://<key>@o1.ingest.sentry.io/<project>). Kept at
  // this place in the list: sentry below names it.
  list.append(QRegularExpression(QStringLiteral("(?i)https?:/{1,2}[0-9a-f]{12,}(?::[0-9a-f]+)?@(?:[A-Za-z0-9.-]{0,100}[.])?sentry[.,]io/[0-9]+")));
  // A Telegram bot token: the bot's id, a colon and 35 characters (core.telegram.org/bots/api).
  // #1940: a bot's id has no leading zero; an xxd row's offset ("00000010:" and its groups) does.
  list.append(QRegularExpression(QStringLiteral("(?<![0-9])[1-9][0-9]{5,11}:[A-Za-z0-9_-]{30,}")));
  return list;
 }();
 // The Sentry DSN pattern: its scheme starts a word as a password URL's does, its key is judged on its
 // own (not on any query after it), and one match a segment is enough (Sol on #1903).
 const QRegularExpression* sentry=nullptr;for(const auto& pattern:urls)if(pattern.pattern().contains(QLatin1String("sentry")))sentry=&pattern;
 for(const auto& pattern:urls){
  for(auto it=pattern.globalMatch(segment.text);it.hasNext();){
   const auto m=it.next();
   // A URL's scheme starts a piece or follows a separator ("DATABASE_URL=postgres://…", a CSV row's comma),
   // never inside a word.
   static const QString separators=QStringLiteral("=:,\"'`(<[“‘");
   const int at=int(m.capturedStart());
   if((&pattern==&urls.first()||&pattern==sentry)&&!pieceStart(segment,at)&&!(at>0&&separators.contains(segment.text.at(at-1))))continue;
   if(&pattern==sentry){
    const auto text=m.captured();const auto key=text.mid(text.indexOf(QLatin1String("//"))+2);
    if(masked(key.left(key.indexOf('@'))))continue;
    out.append(from(pieceAt(segment,m.capturedStart()),pieces-1));break;
   }
   // A URL's password as read, from the user's colon to the @ (or the end, the @ lost): a
   // placeholder or a reference is no secret; digits alone are a password like any other. Digits
   // after the colon that end a recognized word are a port, the @ never lost (Sol on #1903).
   if(&pattern==&urls.first()){
    const auto text=m.captured();const auto scheme=text.indexOf(QLatin1String("//"));
    const auto colon=text.indexOf(':',scheme<0?0:scheme+2);
    auto password=text.mid(colon+1);
    // #1965: a password may hold an @ itself, and start with one. In the recognized word that holds the
    // match's end, and the words recognition split from it with no space, it runs to the last @ before the
    // host's path, query or fragment, found in one pass; a word after a space (an address in the same
    // sentence) never joins it, and the query is never judged as the password (Sol on #1967).
    {const int end=int(m.capturedEnd());
     // The password and its @ must be one word: every box boundary from the user's colon to the @ joined with
     // no space. An @ in a word after a space starts another word ("localhost:3000" "a@b.co,c@d.co"), and
     // there is no extension (CodeRabbit and Sol on #1967).
     bool spaced=false;
     for(int p=pieceAt(segment,m.capturedStart()+colon)+1;p<=pieceAt(segment,end)&&!spaced;++p)spaced=!glued(p);
     if(end<segment.text.size()&&segment.text.at(end)=='@'&&!spaced){
      // The next box is looked at only when the scan reaches the current one's end (Sol on #1967).
      int piece=pieceAt(segment,end),stopAt=pieceEnd(piece),last=end;
      for(int i=end+1;i<int(segment.text.size());++i){
       if(i>=stopAt){if(piece+1<pieces&&glued(piece+1)){++piece;stopAt=pieceEnd(piece);}else break;}
       const QChar c=segment.text.at(i);if(c=='/'||c=='?'||c=='#'||c.isSpace())break;if(c=='@')last=i;
      }
      if(last>end)password=segment.text.mid(m.capturedStart()+colon+1,last-(m.capturedStart()+colon+1));
     }}
    if(password.size()<3)continue;
    // The port check reads the regex's own password: one the scan extended to a later @ is a password
    // whatever digits it starts with (CodeRabbit on #1967).
    if(password==text.mid(colon+1)){
     qsizetype d=colon+1;while(d<text.size()&&text.at(d).isDigit()&&d-colon<=5)++d;
     // ...unless the next word starts with the @ ("alice:1234" "@db"): then the digits are a password.
     const int after=int(m.capturedStart()+d);
     if(d>colon+1&&d-colon<=6&&pieceStart(segment,after)&&!(after<segment.text.size()&&segment.text.at(after)=='@'))continue;
    }
    if(!secretValue(password,true))continue;
   }
   // A webhook whose credentials are all masked stays visible: the last path part, read to the end
   // of its recognized word ("…/B5bIUb" "************"), and every key, token or sig parameter in
   // the URL; one unmasked credential keeps it covered (Sol on #1903).
   if(&pattern!=&urls.first()){
    const int endPiece=pieceAt(segment,int(m.capturedEnd()-1));
    const int urlEnd=endPiece+1<segment.starts.size()?segment.starts.at(endPiece+1):int(segment.text.size());
    if(webhookCredentialsMasked(segment.text.mid(m.capturedStart(),urlEnd-m.capturedStart())))continue;
   }
   out.append(from(pieceAt(segment,m.capturedStart()),pieces-1));
  }
 }
 // #1941: a Discord bot token: the bot's id in base64 (17 to 20 digits), a dot, 6 characters of its
 // time, a dot and its HMAC (27 to 40). Only the token's own pieces are covered.
 {static const QRegularExpression discord(QStringLiteral("(?<![A-Za-z0-9_-])([MNO][A-Za-z0-9_-]{22,26})[.,]([A-Za-z0-9_-]{6})[.,]([A-Za-z0-9_-]{27,40})(?![A-Za-z0-9_-])"));
  for(auto it=discord.globalMatch(segment.text);it.hasNext();){
   const auto m=it.next();
   const auto id=QByteArray::fromBase64(m.captured(1).toLatin1(),QByteArray::Base64UrlEncoding);
   if(id.size()<17||std::count_if(id.cbegin(),id.cend(),[](char c){return c>='0'&&c<='9';})<id.size()-1)continue;
   out.append(from(pieceAt(segment,int(m.capturedStart())),pieceAt(segment,int(m.capturedEnd()-1))));
  }}
 // Assignments inside a piece, at its start or after a separator of JSON, CSV or a query string
 // ({"…","TOKEN":"…"}, NAME,value,owner, ?api_key=…&): the piece is covered when the value there is a
 // secret's.
 // A quoted value is read to its closing quote, whatever it holds ({"password":"!&%?"}; Sol on #1903).
 static const QRegularExpression inner(QStringLiteral("(?:^(?:[+-]|\\{\\+|\\[-)?|[,{;&?(\\[])\\s?[\"']?([A-Za-z_][A-Za-z0-9_.-]{1,63})[\"']?\\s?([=:,])\\s?(?:\"([^\"]{4,200})(?:\"|$)|'([^']{4,200})(?:'|$)|([^,\"'&;}\\s]{4,}))"));
 // ...and as read word by word, unquoted, so a value whose closing quote recognition put in the next
 // word, or a query assignment inside a quoted URL (…&password=…), is still found (Sol on #1903).
 static const QRegularExpression bare(QStringLiteral("(?:^(?:[+-]|\\{\\+|\\[-)?|[,{;&?(\\[])\\s?[\"']?([A-Za-z_][A-Za-z0-9_.-]{1,63})[\"']?\\s?([=:,])\\s?[\"']?([^,\"'&;}\\s]{4,})"));
 for(int p=0;p<pieces;++p){
  const auto text=segment.text.mid(segment.starts.at(p),pieceEnd(p)-segment.starts.at(p));
  bool covered=false;
  // Each pattern is tried again from inside the value it just read, so an assignment within that value
  // (a query's ?password=… inside a quoted URL) is found too (#1915).
  for(const auto* pattern:{&inner,&bare})for(qsizetype at=0;at<text.size()&&!covered;){
   const auto m=pattern->match(text,at);if(!m.hasMatch())break;
   at=qMax(at+1,m.capturedStart(2)+1);
   // After a comma (a CSV row) the value needs a digit and a letter, so "Password,please" stays visible.
   const auto value=pattern==&bare?m.captured(3):!m.captured(3).isEmpty()?m.captured(3):!m.captured(4).isEmpty()?m.captured(4):m.captured(5);
   if(m.captured(2)==QLatin1String(",")&&!(hasDigit(value)&&std::any_of(value.cbegin(),value.cend(),[](QChar c){return c.isLetter();})))continue;
   const bool declared=m.captured(2)==QLatin1String(":")&&(pattern==&inner?m.capturedLength(5)>0:!QStringLiteral("\"'").contains(text.at(qMax(0,m.capturedStart(3)-1))));
   // #3779: skip only when urlPasswordMatches() actually covered this exact parameter's value,
   // so sub-word spans stay narrow without ever dropping anything structuralMatches() covered before.
   const int valGroup=pattern==&bare?3:(!m.captured(3).isEmpty()?3:!m.captured(4).isEmpty()?4:5);
   const int vFrom=int(m.capturedStart(valGroup)),vTo=int(m.capturedEnd(valGroup));
   const auto coveredByUrl=[&](int w,int fromOff,int toOff){
    const auto it=urlCovered.constFind(w);if(it==urlCovered.cend())return false;
    return std::any_of(it->cbegin(),it->cend(),[&](const WordSpan& s){return s.from<=fromOff&&s.to>=toOff;});
   };
   if(m.captured(2)==QLatin1String("=")&&coveredByUrl(segment.words.at(p),vFrom,vTo))continue;
   if(secretName(m.captured(1))&&secretValue(value,passwordName(m.captured(1)),m.captured(1),declared)){
    int last=p;while(last+1<pieces&&glued(last+1))++last;
    // A quoted value whose closing quote is in a later word ("N4!&v" "blue-lake\"}") runs to it (Sol on #1916).
    const QChar quote=m.capturedLength(3)>0?QChar('"'):QChar('\'');
    if(pattern==&inner&&(m.capturedLength(3)>0||m.capturedLength(4)>0)&&m.capturedEnd()==text.size()&&!m.captured().endsWith(quote)){
     for(int q=last+1;q<pieces&&q<=last+6;++q)if(segment.text.mid(segment.starts.at(q),pieceEnd(q)-segment.starts.at(q)).contains(quote)){last=q;break;}
    }
    out.append(from(p,last));covered=true;}
  }
 }
 // Assignments, from a piece's start (after a line number recognition joined to it, or a diff's sign,
 // #1941: "+DB_PASSWORD=…", "{+API_TOKEN=…").
 static const QRegularExpression assignment(QStringLiteral("^(?:[0-9]{1,5})?(?:[+-]|\\{\\+|\\[-)?[\"'`“‘]?([A-Za-z_][A-Za-z0-9_.-]{1,63})[\"'`”’]?\\s?([=:]|$)"));
 for(int p=0;p<pieces;++p){
  const auto m=assignment.match(segment.text.mid(segment.starts.at(p),pieceEnd(p)-segment.starts.at(p)));
  if(!m.hasMatch())continue;
  auto name=m.captured(1);
  // #2991: a name read in two at its underscore ("api_ key=…", "api _key=…"): both halves name it. The gap is a split's
  // (0.12 of the line's height), not a space's (0.3 and more): "private _key=…" is two words.
  const bool quoted=m.capturedStart(1)!=0;
  if(p>0&&!quoted&&(name.startsWith('_')||segment.text.at(pieceEnd(p-1)-1)=='_')){
   static const QRegularExpression half(QStringLiteral("^(?:[+-]|\\{\\+|\\[-)?[\"'`“‘]?([A-Za-z][A-Za-z0-9_.-]{0,62})$"));
   const auto before=half.match(segment.text.mid(segment.starts.at(p-1),pieceEnd(p-1)-segment.starts.at(p-1)));
   const auto& left=candidates.at(segment.words.at(p-1)).rect;const auto& right=candidates.at(segment.words.at(p)).rect;const int height=qMax(left.height(),right.height());
   if(before.hasMatch()&&right.left()-(left.right()+1)<=0.2*height&&2*std::abs(left.center().y()-right.center().y())<=height)name=before.captured(1)+name;
  }
  if(!secretName(name))continue;
  // #3779: skip only when urlPasswordMatches() already covered this assignment's value on this word.
  if(m.captured(2)==QLatin1String("=")){
   const int vFrom=int(m.capturedEnd()),vTo=pieceEnd(p)-segment.starts.at(p);
   const auto it=urlCovered.constFind(segment.words.at(p));
   if(vFrom<vTo&&it!=urlCovered.cend()&&std::any_of(it->cbegin(),it->cend(),[&](const WordSpan& s){return s.from<=vFrom&&s.to>=vTo;}))continue;
  }
  // The value in the same piece: that piece and what recognition split off it.
  const int valueAt=segment.starts.at(p)+int(m.capturedEnd());
  if(valueAt<pieceEnd(p)){
   int last=p;while(last+1<pieces&&glued(last+1))++last;
   if(!secretValue(segment.text.mid(valueAt,pieceEnd(last)-valueAt),passwordName(name),name,m.captured(2)==QLatin1String(":")))continue;
   out.append(from(p,last));continue;
  }
  // The value in the next piece (after a lone "=" or ":" piece too), the last on the segment. A name
  // with no separator of its own needs that lone one.
  int first=p+1;
  const bool lone=first<pieces&&(plain.at(segment.words.at(first))=="="||plain.at(segment.words.at(first))==":");
  if(m.capturedLength(2)==0&&!lone)continue;
  if(lone)++first;
  if(first>=pieces)continue;
  // Authorization: Bearer <token> — the scheme stays visible.
  static const QSet<QString> schemes{"bearer","basic","token","bot","digest"};
  if(name.compare(QLatin1String("authorization"),Qt::CaseInsensitive)==0&&first+1<pieces&&schemes.contains(plain.at(segment.words.at(first)).toLower()))++first;
  int last=first;while(last+1<pieces&&glued(last+1))++last;
  if(last!=pieces-1)continue;
  const bool declared=m.captured(2)==QLatin1String(":")||(lone&&plain.at(segment.words.at(p+1))==QLatin1String(":"));
  if(!secretValue(segment.text.mid(segment.starts.at(first),pieceEnd(last)-segment.starts.at(first)),passwordName(name),name,declared))continue;
  out.append(from(first,last));
 }
 return out;
}
// #2084: whether a word names a secret: a part of it, split at anything but a letter, at a
// lowercase-to-capital change and before the last capital of a run of them, is a secret word (TOKEN,
// apiKey, APISecret, my-secret.txt).
bool namesSecret(const QString& word) {
 static const QSet<QString> secrets{"secret","key","token","password","passwd","passcode","passcodes","pwd","signing","private","hmac","auth","credential","credentials","apikey","api"};
 static const QRegularExpression parts(QStringLiteral("[^A-Za-z]+|(?<=[a-z])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])"));
 const auto split=word.split(parts,Qt::SkipEmptyParts);
 return std::any_of(split.cbegin(),split.cend(),[](const QString& part){return secrets.contains(part.toLower());});
}
// #1940: words that show public data rather than a key, by what the screen shows around them. They take
// no part in the hex, base64 and repeated runs; a known prefix's token or a JSON web token in one is
// never public, and a secret-named setting, a password URL and a PEM block are found as before.
//  - a hex dump's row: an offset (00000010:, 0010) and six byte or word groups or more (xxd, hexdump,
//    Wireshark), or twelve byte groups or more without one; and a fingerprint of ten groups of four;
//  - a digest (32, 40, 56, 64, 96 or 128 hex characters, one more or less as read) that starts its row
//    before a ref (refs/…, HEAD) or a file name (sha256sum's "<hex>  name.iso"), and the digest rows that
//    follow a checksum or git plumbing command (sha256sum, git rev-parse, show-ref, ls-remote…) up to
//    the first row of anything else;
//  - the value of a label that says it is an identifier, a public key or a signature (Event ID:,
//    trace_id=, x-amz-id-2:, Change-Id:, tree, parent, PublicKey =, h1:, a DKIM header's b= and bh=),
//    in that label's alphabet and up to its usual length; a
//    label of no fixed length runs on over the rows below it that hold its alphabet alone. A qualifier
//    before "ID" or "Key" that is not in the list ("Secret ID:", "Access Key:") makes no label.
QSet<int> publicWords(const QMap<int,QList<int>>& lines,const QList<QString>& plain,const QList<RecognizedWord>& candidates) {
 QSet<int> out;
 const auto keys=lines.keys();
 const auto mapped=[](const QString& word){QString m=word;for(auto& c:m){c=hexConfusions().value(c,c);if(c==QChar('@'))c=QChar('0');}return m;};
 const auto isHex=[](QChar c){return (c>='0'&&c<='9')||(c>='a'&&c<='f')||(c>='A'&&c<='F');};
 const auto hexish=[&](const QString& word){const auto m=mapped(word);if(m.isEmpty())return false;qsizetype other=0;for(const auto c:m)if(!isHex(c))++other;return other*8<=m.size();};
 const auto allHex=[&](const QString& word){const auto m=mapped(word);return !m.isEmpty()&&std::all_of(m.cbegin(),m.cend(),isHex);};
 const auto prefixed=[&](int w){
  Segment one;one.words={w};one.starts={0};one.text=plain.at(w);QList<Found> found;segmentMatches(one,0,0,found);
  return std::any_of(found.cbegin(),found.cend(),[](const Found& f){return f.length>0;});
 };
 const auto mark=[&](int w){if(!prefixed(w))out.insert(w);};
 // Words that are the evidence for a public one (its label, the file name or ref after a digest): they
 // are no unknown neighbour (below).
 QSet<int> known;
 // #2084: the file names among them that end a digest's row whole (name.ext), whose row a token's head
 // can't end (the fail-closed guard below).
 QSet<int> names;
 const auto glyph=[&](int w){return double(candidates.at(w).rect.width())/qMax<qsizetype>(1,plain.at(w).size());};
 const auto gap=[&](int a,int b){return double(candidates.at(b).rect.left()-candidates.at(a).rect.right())/qMax(1.0,qMax(glyph(a),glyph(b)));};
 // The words of a row from `from` on, up to a gap of four characters (a column or a pane beside it).
 const auto column=[&](const QList<int>& row,int from){int end=from;while(end<row.size()&&(end==from||gap(row.at(end-1),row.at(end))<=4.0))++end;return end;};
 // The first word after an editor's line number or a lone mark.
 const auto leadOf=[&](const QList<int>& line){
  static const QRegularExpression number(QStringLiteral("^\\d{1,5}$"));
  if(line.size()>1&&(number.match(plain.at(line.first())).hasMatch()||std::none_of(plain.at(line.first()).cbegin(),plain.at(line.first()).cend(),[](QChar c){return c.isLetterOrNumber();})))return 1;
  return 0;
 };
 // The words of a digest starting at word i: up to six, joined while hex, to a digest's length.
 // #2084: the longest such join, so a SHA-256 that recognition split after 39 to 42 characters is
 // not taken for a SHA-1 with its remainder left over.
 const auto digestAt=[&](const QList<int>& line,int i){
  // The gap is measured from the furthest right edge so far: recognition can box a stray "fF" inside
  // the piece before it.
  QString joined;int best=0,furthest=i;
  for(int j=i;j<line.size()&&j<i+6;++j){
   const auto& t=plain.at(line.at(j));
   // ...and past a whole digest only with less than a space before the next piece: two digests or a
   // digest and a hex secret printed side by side are not one.
   const bool whole=best==j-i&&best>0;
   if(!hexish(t)||(j>i&&gap(line.at(furthest),line.at(j))>(whole?0.95:1.5)))break;
   if(candidates.at(line.at(j)).rect.right()>candidates.at(line.at(furthest)).rect.right())furthest=j;
   joined+=t;
   if(joined.size()>130)break;
   for(const int length:{32,40,56,64,96,128})if(std::abs(int(joined.size())-length)<=2&&hasDigit(mapped(joined)))best=j-i+1;
  }
  return best;
 };
 // #2084: the end of a file name that starts at word `at` of a row, before `end`, or -1. As recognition
 // reads one: after sha256sum's binary-mode "*" read as a mark of its own or stuck to it ("=", "|",
 // "~=", "+"); with its extension split off at the dot ("IMG_20261117_082356." "jpg"); with spaces
 // ("Screenshot From 2026-11-10 01-21-08.png") when `spaced` (after a gap of two spaces), up to five
 // words with a digit among them, none naming a secret and none token-like (eight letters and digits
 // or more, with both, before its extension).
 static const QRegularExpression markWord(QStringLiteral("^[*=|~+§]{1,2}$")),markLead(QStringLiteral("^[*=|~+§]{1,2}(?=[A-Za-z0-9_.])")),extension(QStringLiteral("^[A-Za-z][A-Za-z0-9]{0,11}$"));
 const auto fileEnd=[&](const QList<int>& row,int at,int end,const QRegularExpression& file,bool spaced){
  if(at+1<end&&markWord.match(plain.at(row.at(at))).hasMatch())++at;
  // The name's words: pieces with less than a space between them joined back, and an extension split
  // off at its dot, in one or two pieces ("." "jpg", "." "j" "pg").
  QStringList words;QList<int> ends;
  for(int j=at;j<end&&words.size()<5;++j){
   auto t=plain.at(row.at(j));
   if(j==at)t.remove(markLead);
   for(;;){
    if(j+1<end&&gap(row.at(j),row.at(j+1))<0.75){t+=plain.at(row.at(++j));continue;}
    if(!t.endsWith('.'))break;
    if(j+1<end&&gap(row.at(j),row.at(j+1))<=1.5&&extension.match(plain.at(row.at(j+1))).hasMatch()){
     t+=plain.at(row.at(++j));
     if(j+1<end&&gap(row.at(j),row.at(j+1))<=1.5&&extension.match(t.mid(t.lastIndexOf('.')+1)+plain.at(row.at(j+1))).hasMatch())t+=plain.at(row.at(++j));
    }
    break;
   }
   words.append(t);ends.append(j+1);
  }
  for(int k=0;k<words.size();++k){
   if(!file.match(words.at(k)).hasMatch())continue;
   if(k==0)return ends.at(0);
   if(!spaced||!hasDigit(words.mid(0,k+1).join(QString())))return -1;
   for(int i=0;i<=k;++i){
    const auto& word=words.at(i);const auto dot=word.lastIndexOf('.');const auto stem=dot>0?word.left(dot):word;
    int alnum=0;bool digit=false,letter=false;for(const auto c:stem)if(c.isLetterOrNumber()){++alnum;digit=digit||c.isDigit();letter=letter||c.isLetter();}
    if((alnum>=8&&digit&&letter)||namesSecret(word))return -1;
   }
   return ends.at(k);
  }
  return -1;
 };
 static const QRegularExpression command(QStringLiteral("\\b(?:md[5S]|sha[0-9SlI]{0,3}|b2|b3|ck)sum\\b|\\bgit\\b.*\\b(?:rev-parse|show-ref|ls-remote|rev-list|merge-base|hash-object|write-tree|cat-file|submodule)\\b|\\b(?:podman|docker)\\b.*(?:--no-trunc|\\binspect\\b|--digests)"),QRegularExpression::CaseInsensitiveOption);
 static const QRegularExpression file(QStringLiteral("^\\*?[^\\s=:]*[A-Za-z0-9_)-]\\.[A-Za-z][A-Za-z0-9]{0,11}$|^[^\\s=:]*/[^\\s=:]+$"));
 // #2084: the rows that start with a digest and more words in its column, by row: where the digest
 // starts, its words, the column's end, and whether the row shows a file name or ref after it.
 struct Listed {int lead=0;int digest=0;int end=0;bool named=false;};
 QHash<int,Listed> listed;
 // #2084: the rows of git log's abbreviated and full hashes: where they start and how many words.
 QHash<int,QPair<int,int>> logged;
 for(int k=0;k<keys.size();++k){
  const auto& line=lines[keys.at(k)];const int n=int(line.size());const int lead=leadOf(line);
  // A W3C traceparent, a word of its own.
  for(const int w:line){
   static const QRegularExpression shape(QStringLiteral("^[\"']?0[0-9a-f]-[0-9a-f]{32}-[0-9a-f]{16}-0[0-9a-f][\"',;]*$"));
   if(shape.match(plain.at(w)).hasMatch())mark(w);
  }
  // A subresource integrity digest (sha512-…, its 512 as recognition reads it: shaS12-, sha51i2-) and the
  // words of its base64 joined after it, up to the digest's length.
  for(int i=0;i<n;++i){
   static const QRegularExpression sri(QStringLiteral("^[\"'{(]?(?:integrity:)?sha(256|384|512|[0-9SlIi|]{3,4})-([A-Za-z0-9+/=]*)[\"',;})]*$"));
   const auto m=sri.match(plain.at(line.at(i)));if(!m.hasMatch())continue;
   const int length=m.captured(1)==QLatin1String("256")?44:m.captured(1)==QLatin1String("384")?64:88;
   qsizetype total=m.capturedLength(2);mark(line.at(i));
   static const QRegularExpression piece(QStringLiteral("^[A-Za-z0-9+/=]+[\"',;})]*$"));
   for(int j=i+1;j<n&&gap(line.at(j-1),line.at(j))<=2.0&&piece.match(plain.at(line.at(j))).hasMatch()&&total+plain.at(line.at(j)).size()<=length+4;++j){total+=plain.at(line.at(j)).size();mark(line.at(j));i=j;}
  }
  // A hex dump's row.
  {// The offset as read: one character of it may be misread ("Q0O0bO" for 000000b0).
   const auto offsetWord=[&](const QString& word){
    auto m=mapped(word);if(m.endsWith(':'))m.chop(1);
    if(m.size()<4||m.size()>10||!hasDigit(m))return false;
    return std::count_if(m.cbegin(),m.cend(),[&](QChar c){return !isHex(c);})<=1;
   };
   const bool hasOffset=lead<n&&offsetWord(plain.at(line.at(lead)));
   const int start=hasOffset?lead+1:lead;int groups=0,fours=0,odd=0,j=start;
   for(;j<n;++j){
    const auto& t=plain.at(line.at(j));
    if((t.size()==2||t.size()==4)&&allHex(t)){++groups;fours+=t.size()==4?1:0;continue;}
    if(t.size()<=4&&(odd+1)*4<=groups+4){++odd;continue;}
    break;
   }
   // The words after the groups, in their column, are the row's own bytes as text (the ASCII column),
   // however read.
   if((hasOffset&&groups>=6)||(!hasOffset&&groups>=12&&fours==0)){for(int i=hasOffset?lead:start;i<j;++i)mark(line.at(i));for(int i=j;i<column(line,j);++i)known.insert(line.at(i));}}
  // A fingerprint: ten groups of four, no more.
  for(int i=0;i+10<=n;++i){
   const auto four=[&](int at){return at>=0&&at<n&&plain.at(line.at(at)).size()==4&&allHex(plain.at(line.at(at)));};
   if(four(i-1))continue;
   int j=i;while(four(j))++j;
   if(j-i==10){for(int g=i;g<j;++g)mark(line.at(g));}
   i=qMax(i,j-1);
  }
  // A digest before a ref or a file name in its own column (within four characters of it: a file name
  // in a pane beside it is no evidence), the rest of that column at most a word in brackets
  // ("(v2.2.1)", git submodule status) or a ref's "^{}".
  if(const int d=digestAt(line,lead);d>0&&lead+d<n&&gap(line.at(lead+d-1),line.at(lead+d))<=4.0){
   const int end=column(line,lead+d);
   const auto& next=plain.at(line.at(lead+d));
   static const QRegularExpression aside(QStringLiteral("^\\(.*\\)$"));
   const bool rest=end==lead+d+1||(end==lead+d+2&&aside.match(plain.at(line.at(lead+d+1))).hasMatch());
   // #2084: or a file name as recognition reads it, the whole rest of the column.
   const bool named=fileEnd(line,lead+d,end,file,gap(line.at(lead+d-1),line.at(lead+d))>=1.5||markWord.match(next).hasMatch())==end;
   if((rest&&(next.startsWith(QLatin1String("refs/"))||next.startsWith(QLatin1String("HEAD"))||file.match(next).hasMatch()))||named){
    for(int i=lead;i<lead+d;++i)mark(line.at(i));
    for(int i=lead+d;i<end;++i)known.insert(line.at(i));
    if(file.match(plain.at(line.at(end-1))).hasMatch())names.insert(line.at(end-1));
    listed.insert(k,{lead,d,end,true});
   }else listed.insert(k,{lead,d,end,false});
  }
  // #2084: "sha256:" stuck to its value as recognition reads a lockfile's hash: its 256 or 512 misread
  // (sha25e, sha2S6, shaS12) and its colon read as l, I, J, f, |, [ or ( or lost, then hex as read.
  // The value is the rest of that word and the hex words joined after it (up to six, each within one
  // and a half characters, less than a space once it is whole), to a digest's length within two; only
  // those words are skipped, and only for a misread label on a row with no secret word.
  for(int i=0;i<n;++i){
   static const QRegularExpression glued(QStringLiteral("^[\"'(\\[]?sha(?:1|224|256|384|512|2[5S][6e]|[5S][1lI]2)[:;lIiJjft|!\\[\\](]{0,3}(?=[0-9a-fA-FoOlI]{6})"));
   const auto m=glued.match(plain.at(line.at(i)));if(!m.hasMatch())continue;
   // Read right, "sha256:" is a hash word and takes the hash-word rule, with its veto (Sol on #2090);
   // misread, it is skipped only on a row that names no secret and not after an authorization scheme.
   static const QRegularExpression exact(QStringLiteral("^[\"'(\\[]?sha(?:1|224|256|384|512)[:-]"),QRegularExpression::CaseInsensitiveOption);
   static const QSet<QString> schemes{"bearer","basic","token","bot","digest","negotiate"};
   if(exact.match(plain.at(line.at(i))).hasMatch()||(i>0&&schemes.contains(plain.at(line.at(i-1)).toLower()))||std::any_of(line.cbegin(),line.cend(),[&](int w){return namesSecret(plain.at(w));}))continue;
   QString value=plain.at(line.at(i)).mid(m.capturedLength());int last=-1;
   for(int j=i;j<n&&j<i+6;++j){
    // Past a whole digest only with less than a space before the next piece, as in digestAt.
    if(j>i){if(!hexish(plain.at(line.at(j)))||gap(line.at(j-1),line.at(j))>(last==j-1?0.95:1.5))break;value+=plain.at(line.at(j));}
    else if(!hexish(value))break;
    for(const int length:{32,40,64,96,128})if(std::abs(int(value.size())-length)<=2)last=j;
   }
   if(last>=0){for(int j=i;j<=last;++j)mark(line.at(j));i=last;}
  }
  // #2084: git log's abbreviated hash before its full one (--format='%h %H …'): a word of 7 to 12
  // characters with a digit, hex as read but for one character, then (within four characters) a SHA-1
  // or SHA-256 whose start reads the same but for two characters as recognition misreads them
  // ("©3724d5" "¢c3724d57b…"), or of 6 but for one (its first character lost), on a row that names
  // no secret. Such a row counts only beside another of the same form, its abbreviation within four
  // characters of this one's, right above or below (a log's rows; below).
  if(lead+1<n&&gap(line.at(lead),line.at(lead+1))<=4.0){
   const auto fold=[&](const QString& word){auto m=mapped(word).toLower();m.replace(QChar(0xa2),QChar('c'));return m;};
   const auto abbreviated=fold(plain.at(line.at(lead)));
   const int m=int(abbreviated.size());
   if(m>=6&&m<=12&&hasDigit(abbreviated)&&std::count_if(abbreviated.cbegin(),abbreviated.cend(),[&](QChar c){return !isHex(c);})<=1){
    const int d=digestAt(line,lead+1);
    QString full;for(int i=lead+1;i<lead+1+d;++i)full+=plain.at(line.at(i));
    if(d>0&&(std::abs(int(full.size())-40)<=2||std::abs(int(full.size())-64)<=2)&&std::none_of(line.cbegin(),line.cend(),[&](int w){return namesSecret(plain.at(w));})){
     // The edit distance from the abbreviated hash to the nearest start of the full one.
     const auto start=fold(full).left(m+2);
     QList<int> previous(start.size()+1),current(start.size()+1);
     std::iota(previous.begin(),previous.end(),0);
     for(int i=1;i<=m;++i){
      current[0]=i;
      for(int j=1;j<=start.size();++j)current[j]=std::min({previous[j]+1,current[j-1]+1,previous[j-1]+(abbreviated.at(i-1)==start.at(j-1)?0:1)});
      std::swap(previous,current);
     }
     if(*std::min_element(previous.cbegin(),previous.cend())<=(m>=7?2:1))logged.insert(k,{lead,d+1});
    }
   }
  }
  // The digest rows after a checksum or git plumbing command, in the command's own column: the row is
  // cut into columns at gaps of four characters (panes side by side), and a column whose words, after a
  // line number, hold the whole command starts it. Each digest row below has its digest where that
  // column starts (within four characters, after a line number), right below the row before (within
  // two and a half of its heights), and the same form as the first: a digest alone, or a digest and
  // one more word in its column (the file name), never an "=". Anything else ends the rows.
  {const auto columnsOf=[&](const QList<int>& row){QList<int> starts{0};for(int i=1;i<row.size();++i)if(gap(row.at(i-1),row.at(i))>4.0)starts.append(i);return starts;};
   const auto skipNumber=[&](const QList<int>& row,int at,int end){static const QRegularExpression number(QStringLiteral("^\\d{1,5}$"));return at+1<end&&number.match(plain.at(row.at(at))).hasMatch()?at+1:at;};
   // A line number is skipped on the digest rows only when the command's row has one too (one gutter),
   // the rows are measured from the command's own column, and an "=" anywhere on a row ends them.
   int commandStart=-1,commandWord=-1;bool numbered=false;
   for(const int c:columnsOf(line)){
    const int end=column(line,c);const int at=skipNumber(line,c,end);
    QStringList words;for(int i=at;i<end;++i)words.append(plain.at(line.at(i)));
    if(command.match(words.join(' ')).hasMatch()){commandStart=candidates.at(line.at(at)).rect.left();commandWord=at;numbered=at>c;break;}
   }
   if(commandStart>=0){
    int above=candidates.at(line.at(commandWord)).rect.top(),height=candidates.at(line.at(commandWord)).rect.height(),form=-1;
    for(int m=k+1;m<keys.size()&&m<=k+200;++m){
     const auto& row=lines[keys.at(m)];int at=-1,end=0;
     for(const int c:columnsOf(row)){
      const int e=column(row,c);const int a=numbered?skipNumber(row,c,e):c;
      if(std::abs(candidates.at(row.at(a)).rect.left()-commandStart)<=4*glyph(row.at(a))){at=a;end=e;break;}
     }
     if(at<0)break;
     const auto& box=candidates.at(row.at(at)).rect;
     if(box.top()<=above||box.top()-above>2.5*qMax(height,box.height()))break;
     const int d=digestAt(row,at);
     // #2084: the file name as recognition reads it (fileEnd) is one more word too.
     if(d==0||(at+d<end-1&&fileEnd(row,at+d,end,file,true)!=end))break;
     const int shape=at+d<end?1:0;
     if(form>=0&&shape!=form)break;
     // ...and sha256sum's binary-mode "*" read as "=" before the name is no assignment.
     if(std::any_of(row.cbegin(),row.cend(),[&](int w){return plain.at(w).contains('=')&&!(at+d<end&&w==row.at(at+d)&&(markWord.match(plain.at(w)).hasMatch()||markLead.match(plain.at(w)).hasMatch())&&!plain.at(w).mid(2).contains('='));}))break;
     form=shape;above=box.top();height=box.height();
     for(int i=at;i<at+d;++i)mark(row.at(i));
     for(int i=at+d;i<end;++i)known.insert(row.at(i));
     if(at+d<end&&file.match(plain.at(row.at(end-1))).hasMatch())names.insert(row.at(end-1));
    }
   }}
  // Labelled public values: kind 0 hex (with dashes: UUIDs), kind 1 base64; a length of 0 runs on.
  struct Label {int kind;int length;bool dkim=false;bool bare=false;};
  static const QHash<QString,Label> labels{
   {"id",{0,36}},{"eventid",{0,36}},{"traceid",{0,36}},{"spanid",{0,36}},{"parentspanid",{0,36}},{"parentid",{0,36}},{"requestid",{0,36}},{"xrequestid",{0,36}},{"req",{0,36}},{"reqid",{0,36}},
   {"correlationid",{0,36}},{"xcorrelationid",{0,36}},{"bootid",{0,36}},{"machineid",{0,36}},{"invocationid",{0,36}},{"xamzrequestid",{0,36}},{"traceparent",{0,56}},{"changeid",{0,42}},
   {"tree",{0,64,false,true}},{"parent",{0,64,false,true}},{"object",{0,64,false,true}},{"rev",{0,64}},{"revision",{0,64}},
   {"xamzid2",{1,80}},{"xamzcfid",{1,60}},{"publickey",{1,48}},{"pubkey",{1,48}},{"h1",{1,48}},{"xgooglesmtpsource",{1,0}},{"bh",{1,48,true}},{"b",{1,0,true}},
   {"messageid",{1,100}},
  };
  const auto normal=[](const QString& name){QString out;for(const auto c:name)if(c.isLetterOrNumber())out+=c.toLower();return out;};
  const auto inAlphabet=[&](QString t,int kind){
   static const QString quotes=QStringLiteral("\"'`“”‘’");
   while(!t.isEmpty()&&(quotes.contains(t.back())||t.back()==','||t.back()==';'))t.chop(1);
   while(!t.isEmpty()&&quotes.contains(t.front()))t.remove(0,1);
   if(t.isEmpty()||t.contains(':'))return false;
   qsizetype other=0;
   if(kind==0){const auto m=mapped(t);for(const auto c:m)if(!isHex(c)&&c!='-')++other;return other*8<=m.size()&&hasDigit(m);}
   for(qsizetype i=0;i<t.size();++i){const auto c=t.at(i);if(!(c.isLetterOrNumber()&&c.unicode()<128)&&!QStringLiteral("+/_-").contains(c)&&!(c=='='&&t.mid(i).count('=')==t.size()-i))++other;}
   return other*8<=t.size();
  };
  const auto dkim=[&]{
   for(int m=qMax(0,k-6);m<=k;++m){QStringList words;for(const int w:lines[keys.at(m)])words.append(plain.at(w));const auto text=words.join(' ');
    if(text.contains(QLatin1String("DKIM-Signature"),Qt::CaseInsensitive)||text.contains(QLatin1String("ARC-"))||text.contains(QLatin1String("bh=")))return true;}
   return false;
  };
  for(int i=lead;i<n;++i){
   const auto& t=plain.at(line.at(i));
   // The label's name, and where its value starts: in this word after its ":" or "=", or the next word
   // (after a lone "=" or ":").
   qsizetype sep=-1;for(qsizetype c=0;c<t.size()&&sep<0;++c)if(t.at(c)==':'||t.at(c)=='=')sep=c;
   QString name;int valueWord=-1;QString first;
   if(sep>0&&sep+1<t.size()){name=t.left(sep);valueWord=i;first=t.mid(sep+1);}
   else if(sep>0&&sep+1==t.size()){name=t.left(sep);valueWord=i+1;}
   else if(sep<0&&i+2<n&&(plain.at(line.at(i+1))==QLatin1String("=")||plain.at(line.at(i+1))==QLatin1String(":"))){name=t;valueWord=i+2;}
   else if(sep<0&&i==lead&&i+1<n){name=t;valueWord=i+1;}
   else continue;
   if(valueWord>=n)continue;
   auto key=normal(name);int labelStart=i;
   // "Event" "ID:", "public" "key =": the word before qualifies the label; an unknown one makes none.
   if(i>lead&&(key==QLatin1String("id")||key==QLatin1String("key"))){
    const auto& before=plain.at(line.at(i-1));
    if(std::all_of(before.cbegin(),before.cend(),[](QChar c){return c.isLetter();})&&before.size()<=16&&gap(line.at(i-1),line.at(i))<=1.5){
     key=normal(before)+key;if(!labels.contains(key))continue;
     labelStart=i-1;
    }
   }
   // Recognition's usual misreads of these labels: a doubled x (xX-amz-id-2), i read as t, 1 or l
   // (x-amz-td-2, tracelId, traceld), and an I read beside an i (requestiId).
   auto it=labels.constFind(key);
   if(it==labels.cend()){
    auto fuzzy=key;
    if(fuzzy.startsWith(QLatin1String("xx")))fuzzy.remove(0,1);
    static const QRegularExpression id(QStringLiteral("(?:[itl1]{1,2}|li|il)d(?=2?$)"));
    fuzzy.replace(id,QStringLiteral("id"));
    it=labels.constFind(fuzzy);
   }
   if(it==labels.cend())continue;
   const auto& label=it.value();
   if(label.bare!=(sep<0&&valueWord==i+1))continue;
   if(label.dkim&&!dkim())continue;
   if(first.isEmpty())first=plain.at(line.at(valueWord));
   if(!inAlphabet(first,label.kind))continue;
   qsizetype total=first.size();const auto bound=[&](qsizetype more){return label.length==0||total+more<=label.length*115/100+2;};
   if(!bound(0))continue;
   QList<int> value{line.at(valueWord)};int j=valueWord+1;
   for(;j<n;++j){
    const auto& w=plain.at(line.at(j));
    if(gap(line.at(j-1),line.at(j))>2.0||!inAlphabet(w,label.kind)||!bound(w.size()))break;
    total+=w.size();value.append(line.at(j));
   }
   for(const int w:value)mark(w);
   for(int l=labelStart;l<valueWord;++l)known.insert(line.at(l));
   // A value of no fixed length that ends its row runs on over the rows of its alphabet alone below, as
   // a wrap leaves them: each row it leaves reaches the right edge of the rows around it (within three
   // characters), so a row after a short last one ("client-key-data:" read without its label) is not.
   if(j==n&&label.length==0){
    int right=candidates.at(line.last()).rect.right();
    for(int m=k+1;m<keys.size()&&m<=k+60;++m)right=qMax(right,candidates.at(lines[keys.at(m)].last()).rect.right());
    const auto full=[&](const QList<int>& row){return candidates.at(row.last()).rect.right()>=right-3*glyph(row.last());};
    // ...each right below the one before (within two and a half of its heights) and starting within four
    // characters of the label's row or of the value's start, never in another pane.
    const auto& labelBox=candidates.at(line.first()).rect;const auto& valueBox=candidates.at(line.at(valueWord)).rect;
    for(int m=k+1;m<keys.size()&&m<=k+60&&full(lines[keys.at(m-1)]);++m){
     const auto& row=lines[keys.at(m)];
     const auto& above=candidates.at(lines[keys.at(m-1)].first()).rect;const auto& box=candidates.at(row.first()).rect;const double g=glyph(row.first());
     if(box.top()<=above.top()||box.top()-above.top()>2.5*qMax(above.height(),box.height())||(std::abs(box.left()-labelBox.left())>4*g&&std::abs(box.left()-valueBox.left())>4*g))break;
     if(!std::all_of(row.cbegin(),row.cend(),[&](int w){return inAlphabet(plain.at(w),label.kind);}))break;
     for(const int w:row)mark(w);
    }
   }
   i=qMax(i,j-1);
  }
 }
 for(auto it=logged.cbegin();it!=logged.cend();++it){
  const auto& row=lines[keys.at(it.key())];const auto& box=candidates.at(row.at(it->first)).rect;
  const auto beside=[&](int m){
   const auto other=logged.constFind(m);if(other==logged.cend())return false;
   const auto& near=candidates.at(lines[keys.at(m)].at(other->first)).rect;
   return std::abs(near.left()-box.left())<=4*glyph(row.at(it->first))&&std::abs(near.top()-box.top())<=2.5*qMax(near.height(),box.height());
  };
  if(beside(it.key()-1)||beside(it.key()+1))for(int i=it->first;i<it->first+it->second;++i)mark(row.at(i));
 }
 // #2084: a checksum listing whose command scrolled away: a row with a digest at its start and more
 // words after it in its column, right below or above a row that shows a digest before a file name
 // (its digest starting within four characters of that one's, within two and a half of its heights),
 // is a row of the listing too when recognition broke its name ("Sc" "reen-Capture-…" "-png",
 // "invoice-INV-2026-71617" "-" "pdf"): the name's words run together hold a digit and end in one of
 // ".", "-", "«", "," and a common file extension; no word holds an "=" but sha256sum's mark, and none
 // names a secret. Only a row shown by its own name vouches for another.
 {static const QRegularExpression broken(QStringLiteral("\\d[^\\s=]*[.\\-«,]\\s?(?:png|jpe?g|gif|webp|heic|svg|pdf|txt|csv|md|log|json|xml|ya?ml|gz|xz|bz2?|zst|zip|tar|tgz|7z|iso|img|deb|rpm|AppImage|mp4|webm|mkv|mov|mp3|wav|sql|sh|py|exe|bin|dmg)$"),QRegularExpression::CaseInsensitiveOption);
  QList<int> found;
  for(auto it=listed.cbegin();it!=listed.cend();++it){
   if(it->named)continue;
   const int k=it.key();const auto& row=lines[keys.at(k)];const auto& box=candidates.at(row.at(it->lead)).rect;
   const auto beside=[&](int m){
    const auto other=listed.constFind(m);if(other==listed.cend()||!other->named)return false;
    const auto& near=candidates.at(lines[keys.at(m)].at(other->lead)).rect;
    return std::abs(near.left()-box.left())<=4*glyph(row.at(it->lead))&&std::abs(near.top()-box.top())<=2.5*qMax(near.height(),box.height());
   };
   if(!beside(k-1)&&!beside(k+1))continue;
   QString name;bool clean=true;
   for(int i=it->lead+it->digest;i<it->end&&clean;++i){
    auto t=plain.at(row.at(i));
    if(i==it->lead+it->digest)t.remove(markLead);
    if(t.contains('=')&&!markWord.match(t).hasMatch())clean=false;
    clean=clean&&!namesSecret(t);
    if(!markWord.match(t).hasMatch())name+=t;
   }
   // ...and one word of it shaped like a file's stem: two letters or more first, then "-" or "_" and a
   // digit later in the word ("reen-Capture-2026-10-26-00-49-08", "invoice-INV-2026-71617"), so a
   // date and a word after it ("rotated 2026-01-01 - log", "2026-01-01-utc") are no name (Sol on #2090).
   static const QRegularExpression stem(QStringLiteral("^[^A-Za-z0-9]{0,2}[A-Za-z]{2,}[A-Za-z0-9]*[-_][-_A-Za-z0-9]*\\d"));
   bool stemmed=false;for(int i=it->lead+it->digest;i<it->end;++i)stemmed=stemmed||stem.match(plain.at(row.at(i))).hasMatch();
   if(clean&&stemmed&&broken.match(name).hasMatch())found.append(k);
  }
  for(const int k:found){
   const auto& it=listed[k];const auto& row=lines[keys.at(k)];
   for(int i=it.lead;i<it.lead+it.digest;++i)mark(row.at(i));
   for(int i=it.lead+it.digest;i<it.end;++i)known.insert(row.at(i));
  }}
 // Fails closed: where a public word would have joined a token segment with a word that is neither
 // public nor its evidence and looks like a secret of its own (eight letters and digits or more, with
 // both, after any label in it: a recovery code, a UUID after "API Key:"), that segment's words all stay
 // as they were, so what covered the unknown word before still covers it. A timestamp and an algorithm's
 // name (rsa-sha256) or a memory address (0x4a34d54d92037984) are no such word.
 // A segment that ends its row counts the next row's first segment with it, when that starts its row:
 // a token's wrapped remainder ("KO4T-GZUD" below an X-Amz-Cf-Id at a row's end) was covered with it.
 // Judged on the words as first found, so one segment put back does not make its neighbours' words unknown.
 const auto found=out;
 const auto unknownWord=[&](int w){
  if(found.contains(w)||known.contains(w))return false;
  static const QRegularExpression label(QStringLiteral("^[\"'`“]?[A-Za-z_][A-Za-z0-9_.-]{0,40}[\"'`”]?\\s?[=:]")),time(QStringLiteral("\\d\\d:\\d\\d")),algorithm(QStringLiteral("(?i)sha\\d|md5|rsa|ed25519|x86_64|aarch64|^@?0x[0-9a-f]{1,16}$"));
  auto value=plain.at(w);const auto m=label.match(value);if(m.hasMatch())value=value.mid(m.capturedLength());
  static const QRegularExpression date(QStringLiteral("^\\d{4}-\\d{1,2}-\\d"));
  if(time.match(value).hasMatch()||date.match(value).hasMatch()||algorithm.match(value).hasMatch())return false;
  int alnum=0;bool digit=false,letter=false;for(const auto c:value)if(c.isLetterOrNumber()){++alnum;digit=digit||c.isDigit();letter=letter||c.isLetter();}
  return alnum>=8&&digit&&letter;
 };
 QHash<int,QList<Segment>> plainSegments;for(const int key:keys)plainSegments.insert(key,segments(lines[key],plain,candidates));
 for(int k=0;k<keys.size();++k){
  const auto& line=lines[keys.at(k)];const auto& rowSegments=plainSegments[keys.at(k)];
  for(const auto& segment:rowSegments){
   if(std::none_of(segment.words.cbegin(),segment.words.cend(),[&](int w){return found.contains(w);}))continue;
   bool unknown=std::any_of(segment.words.cbegin(),segment.words.cend(),unknownWord);
   // A known prefix's token or a JSON web token in the segment as joined ("ghp_" "<body>" split by
   // recognition after a public label) keeps it as it was too.
   if(!unknown){QList<Found> tokens;segmentMatches(segment,0,int(segment.words.size())-1,tokens,&candidates);unknown=std::any_of(tokens.cbegin(),tokens.cend(),[](const Found& f){return f.length>0;});}
   // #2084: not after a row that ends with the evidence for its public words (a digest's file name): a
   // token's head would end the row, and the row below is a row of the listing, matched as its own.
   if(!unknown&&segment.words.last()==line.last()&&!names.contains(line.last())&&k+1<keys.size()){
    const auto& next=plainSegments[keys.at(k+1)];
    if(!next.isEmpty()&&next.first().words.first()==lines[keys.at(k+1)].first())unknown=std::any_of(next.first().words.cbegin(),next.first().words.cend(),unknownWord);
   }
   if(unknown)for(const int w:segment.words)out.remove(w);
  }
 }
 return out;
}
// #1941: a value as a label shows it, its quotes and the punctuation closing it taken off.
QString bareValue(QString value) {
 static const QString quotes=QStringLiteral("\"'`“”‘’«»„‹› "),closers=QStringLiteral(",;.)]}");
 while(!value.isEmpty()&&(quotes.contains(value.back())||closers.contains(value.back())))value.chop(1);
 while(!value.isEmpty()&&(quotes.contains(value.front())||value.front()=='('))value.remove(0,1);
 return value;
}
// #1941: a value that reads as a password or key even with words after it: six characters or more, a
// letter, a digit, and a capital or a symbol; no URL, path, address, version or time.
bool strongValue(const QString& raw) {
 const auto value=bareValue(raw);
 if(value.size()<6||value.size()>200||value.contains(QLatin1String("://"))||value.contains('/'))return false;
 static const QRegularExpression address(QStringLiteral("^[^@\\s]+@[^@\\s]+\\.[A-Za-z]{2,}$")),version(QStringLiteral("^[vV]?\\d+(?:[._:-]\\d+)+[A-Za-z]{0,2}$"));
 // A call or a type with its size (varchar(255), sha256(...)) is code.
 static const QRegularExpression call(QStringLiteral("^[A-Za-z_][A-Za-z0-9_.]*\\([^)]*\\)?$"));
 if(address.match(value).hasMatch()||version.match(value).hasMatch()||call.match(value).hasMatch())return false;
 bool letter=false,digit=false,upper=false,lower=false;int symbols=0,inner=0;
 for(qsizetype i=0;i<value.size();++i){const auto c=value.at(i);letter=letter||c.isLetter();digit=digit||c.isDigit();upper=upper||c.isUpper();lower=lower||c.isLower();if(!c.isLetterOrNumber())++symbols;if(i>0&&c.isUpper())++inner;}
 // ...or, with no digit, ten characters or more mixing cases irregularly (two capitals after the first) with
 // a symbol: "WDchbB?snd?FWdLe", not "JavaScript's".
 return (letter&&digit&&(upper||symbols>0))||(value.size()>=10&&upper&&lower&&symbols>0&&inner>=2);
}
// #1941: a quote a backslash escapes ("blue\" jay") closes nothing: an odd run of backslashes before it.
bool escapedAt(const QString& text,qsizetype at) {
 qsizetype slashes=0;while(at-slashes-1>=0&&text.at(at-slashes-1)==QLatin1Char('\\'))++slashes;
 return slashes%2==1;
}
// #1941: a value written in quotes, its closing quote in the same word ('Crane7Queue';, "…",).
// The closing quote matches the opening one ("rockin' blue jay" is not closed by its apostrophe).
// #1964: a value pasted from a document or a chat opens or closes with a curly quote, and German „…“ and
// French «…» quote too. Each opener has its own closers, and a straight double quote falls back to a curly
// one when no straight one closes it (a straight closer is preferred, so "river” orange cedar" runs to cedar).
// A straight single quote closes only itself.
const QString& quoteOpeners() {static const QString openers=QStringLiteral("\"'`\u201C\u2018\u201E\u00AB\u2039");return openers;}
QString closingQuotes(QChar open) {
 switch(open.unicode()){
  case 0x201C:return QStringLiteral("\u201D");
  case 0x2018:return QStringLiteral("\u2019");
  case 0x201E:return QStringLiteral("\u201C\u201D");
  case 0x00AB:return QStringLiteral("\u00BB");
  case 0x2039:return QStringLiteral("\u203A");
  default:return QString(open);
 }
}
QString fallbackQuotes(QChar open) {
 switch(open.unicode()){
  case '"':return QStringLiteral("\u201D");
  case 0x201C:case 0x201E:return QStringLiteral("\"");
  case 0x2018:return QStringLiteral("'");
  default:return {};
 }
}
// The word in [first, first+8] whose quote closes a value opened with `open` at offset `from` of word `first`,
// or -1: an unescaped closer (an odd run of backslashes escapes it, also one the word before ends with,
// recognition having split it off), never an apostrophe between letters ("it’s"), the opener's own closers
// before its fallbacks.
int closingWordIn(const std::function<QString(int)>& text,int n,int first,qsizetype from,const QString& closers) {
  if(closers.isEmpty())return -1;
  for(int w=first;w<n&&w<=first+8;++w){
   const auto u=text(w);const auto before=w>first?text(w-1):QString();
   for(qsizetype c=w==first?from+1:0;c<u.size();++c){
    if(!closers.contains(u.at(c)))continue;
    if(c==0?escapedAt(before+u,before.size()):escapedAt(u,c))continue;
    if((u.at(c)=='\''||u.at(c)==QChar(0x2019))&&c>0&&c+1<u.size()&&u.at(c-1).isLetter()&&u.at(c+1).isLetter())continue;
    return w;
   }
  }
  return -1;
}
int closingWord(const std::function<QString(int)>& text,int n,int first,qsizetype from,QChar open) {
 const int primary=closingWordIn(text,n,first,from,closingQuotes(open));
 return primary>=0?primary:closingWordIn(text,n,first,from,fallbackQuotes(open));
}
bool quotedValue(const QString& raw) {
 if(raw.size()<6||!quoteOpeners().contains(raw.front()))return false;
 qsizetype end=raw.size();while(end>1&&QStringLiteral(",;)]}").contains(raw.at(end-1)))--end;
 return end>5&&closingQuotes(raw.front()).contains(raw.at(end-1))&&!escapedAt(raw,end-1);
}
// #1941: a value a label or a flag names that shows no secret by its shape, whatever the label says (the
// corpus puts decoys under "Secret value:"): public material (a subresource integrity or Twilio SID, an
// SSH, age or PEM public key, a publishable key, a data: URI), a password's hash or a digest, an analytics
// ID, a version, a cloud region, a colour, a code identifier of three words or more run together
// (AbstractSingletonProxyFactoryBean), a call, or a placeholder word.
// publicValue: direct evidence only, which holds under an explicit password label too. shownValue adds what
// is guessed from spelling (a region, a colour, an analytics ID, a code identifier), for values a flag, a
// scheme or a cookie names, where the corpus plants such decoys (Sol on #1952: a password may be spelled
// "us-east-1").
bool publicValue(const QString& raw) {
 const auto value=bareValue(raw);
 static const QRegularExpression shapes(QStringLiteral("^(?:ssh-(?:rsa|ed25519|dss)|ecdsa-sha2-|sk-(?:ssh|ecdsa)-|age1[02-9ac-hj-np-z]{20,}$|npub1|-----BEGIN [A-Z ]*(?:PUBLIC KEY|CERTIFICATE)|data:[a-z]|\\$(?:2[abxy]?|argon2(?:id|i|d)|scrypt|pbkdf2)\\$|(?:sha(?:1|224|256|384|512)|md5|blake2b|blake3)[:-]|pk[_.](?:live|test)_|pk\\.ey|sb_publishable_|[vV]?\\d+(?:\\.\\d+){1,3}(?:[-+][0-9A-Za-z.-]+)?$|TODO$|TBD$|FIXME$)"));
 return shapes.match(value).hasMatch()||publicRun(value);
}
bool shownValue(const QString& raw) {
 const auto value=bareValue(raw);
 static const QRegularExpression shapes(QStringLiteral("^(?:G-[A-Z0-9]{6,12}|UA-\\d+-\\d+|[a-z]{2}(?:-gov)?-[a-z]+-\\d|#[0-9A-Fa-f]{3,8}|[A-Za-z][a-z]+(?:[A-Z][a-z]+){2,})$"));
 return publicValue(raw)||shapes.match(value).hasMatch();
}
// #1941: "password" in the languages of the fuzz report (#1931) and the common ones near them, and the
// labels of a 2FA recovery or setup code, lower case.
const QSet<QString>& translatedPasswords() {
 static const QSet<QString> labels{"passwort","kennwort","mot de passe","contraseña","contrasena","contrasefia","contraseria","contrasenha","contrasefnia","senha","palavra-passe","wachtwoord","lösenord","adgangskode","passord","salasana","heslo","hasło","haslo","jelszó","parolă","parola","şifre","sifre","пароль","密码","密碼","パスワード","비밀번호","암호","κωδικός","κωδικός πρόσβασης","סיסמה","סיסמא","كلمة المرور","كلمة السر","पासवर्ड","mật khẩu","รหัสผ่าน","kata sandi"};
 return labels;
}
// #3788: a translated password label, or a translated password/key paired with a Wi-Fi/WLAN qualifier
// ("WLAN Passwort", "WLAN-Passwort", "Mot de passe Wi-Fi", "Mot de passe du Wi-Fi", "Contraseña Wi-Fi",
// "Contraseña de Wi-Fi", "WLAN-Schlüssel", "Clé Wi-Fi", "Clave Wi-Fi").
enum class TranslatedLabel {None,Password,Wifi};
TranslatedLabel translatedLabelKind(const QStringList& words) {
 if(words.isEmpty()||words.size()>5)return TranslatedLabel::None;
 const auto isPassword=[](const QStringList& w){
  if(w.isEmpty())return false;
  if(translatedPasswords().contains(w.join(' ')))return true;
  if(w.size()>1){QStringList r=w;std::reverse(r.begin(),r.end());if(translatedPasswords().contains(r.join(' ')))return true;}
  return false;
 };
 if(words.size()<=4&&isPassword(words))return TranslatedLabel::Password;
 static const QSet<QString> standaloneWifi{"netzwerkschlüssel","netzwerkschlussel","wlan-netzwerkschlüssel","wlan-netzwerkschlussel","sicherheitsschlüssel","sicherheitsschlussel"};
 if(words.size()==1&&standaloneWifi.contains(words.first()))return TranslatedLabel::Wifi;
 static const QSet<QString> keyWords{"schlüssel","schlussel","schlissel","schliissel","schlitissel","netzwerkschlüssel","netzwerkschlussel","clé","cle","clave","chave","chiave","sleutel","klucz","ключ"};
 const auto isPasswordOrKey=[&](const QStringList& w){return isPassword(w)||(w.size()==1&&keyWords.contains(w.first()));};
 static const QSet<QString> wifiQual{"wi-fi","wifi","wlan","wpa","wpa2","wpa3","psk","wireless"};
 static const QSet<QString> preps{"de","du","des","del","do","da","di","für","fur","fuer","von","vom","van","от","для","of","for"};
 if(words.size()==1){
  const auto& w=words.first();
  for(const auto& q:wifiQual){
   if(w.startsWith(q)&&w.size()>q.size()){
    const auto rest=w.mid(q.size());
    if(rest.front()==QLatin1Char('-')&&isPasswordOrKey({rest.mid(1)}))return TranslatedLabel::Wifi;
    if(rest.front().isLetter()&&rest.front().script()!=QChar::Script_Latin&&isPassword({rest}))return TranslatedLabel::Wifi;
   }
   if(w.endsWith(QLatin1Char('-')+q)&&isPasswordOrKey({w.left(w.size()-q.size()-1)}))return TranslatedLabel::Wifi;
  }
  return TranslatedLabel::None;
 }
 const auto matchRest=[&](const QStringList& rest,bool leadingPrep){
  if(isPasswordOrKey(rest))return true;
  if(rest.size()>=2&&preps.contains(leadingPrep?rest.first():rest.last()))
   return isPasswordOrKey(leadingPrep?rest.mid(1):rest.mid(0,rest.size()-1));
  return false;
 };
 const auto isSplitWifi=[](const QString& a,const QString& b){return (a==QLatin1String("wi")||a==QLatin1String("wi-"))&&b==QLatin1String("fi");};
 if(wifiQual.contains(words.first())&&matchRest(words.mid(1),true))return TranslatedLabel::Wifi;
 if(words.size()>=3&&isSplitWifi(words.at(0),words.at(1))&&matchRest(words.mid(2),true))return TranslatedLabel::Wifi;
 if(wifiQual.contains(words.last())&&matchRest(words.mid(0,words.size()-1),false))return TranslatedLabel::Wifi;
 if(words.size()>=3&&isSplitWifi(words.at(words.size()-2),words.last())&&matchRest(words.mid(0,words.size()-2),false))return TranslatedLabel::Wifi;
 return TranslatedLabel::None;
}
const QSet<QString>& codeLabels() {
 static const QSet<QString> labels{"recovery code","recovery codes","backup code","backup codes","recovery key","backup key","setup key","2fa secret","totp secret","mfa secret","emergency code","emergency codes"};
 return labels;
}
// What a label names: a secret, a password (its value may be digits alone), a Wi-Fi passphrase (its value
// may be several words) or a 2FA code (digits alone too).
enum class Label {None,Secret,Password,Passphrase,Code};
Label labelKind(QStringList words,bool* isTranslated=nullptr) {
 if(isTranslated)*isTranslated=false;
 static const QString lead=QStringLiteral("\"'`“‘([{+-:："),trail=QStringLiteral(":：=\"'`”’)]}");
 QStringList kept;
 for(auto word:words){
  while(!word.isEmpty()&&lead.contains(word.front()))word.remove(0,1);
  while(!word.isEmpty()&&trail.contains(word.back()))word.chop(1);
  // A label's words are words: letters, and digits, - _ . inside them; never an assignment or a URL.
  if(word.isEmpty()||word.size()>40||word.contains('=')||word.contains(':')||word.contains('/')||word.contains('@'))return Label::None;
  if(std::none_of(word.cbegin(),word.cend(),[](QChar c){return c.isLetter();}))return Label::None;
  // ...and none is a password itself (a capital and a digit: "password Winter8700! ETag:"), but WPA2.
  static const QRegularExpression wpa(QStringLiteral("^WPA[23]$"),QRegularExpression::CaseInsensitiveOption);
  if(hasDigit(word)&&std::any_of(word.cbegin(),word.cend(),[](QChar c){return c.isUpper();})&&!wpa.match(word).hasMatch())return Label::None;
  kept.append(word);
 }
 if(kept.isEmpty()||kept.size()>5)return Label::None;
 QStringList lower;for(const auto& w:kept)lower.append(w.toLower());
 const auto translated=translatedLabelKind(lower);
 const auto phrase=lower.join(' ');
 if(kept.size()<=4&&codeLabels().contains(phrase))return Label::Code;
 if(translated==TranslatedLabel::None&&(kept.size()>4||!secretName(kept.join('_'))))return Label::None;
 if(isTranslated)*isTranslated=translated!=TranslatedLabel::None;
 if(translated==TranslatedLabel::Wifi)return Label::Passphrase;
 static const QRegularExpression wifi(QStringLiteral("passphrase|psk|pre-?shared|\\bwpa|wi-?fi|wlan|wireless|network key|security key"));
 // A Wi-Fi setting about the key, not the key (802-11-wireless-security.key-mgmt: wpa-psk; Sol on #1952 kept
 // the general setting names as they were).
 {static const QRegularExpression about(QStringLiteral("(?:mgmt|management|method|cipher|proto|protocol|pairwise|group|flags)$"));
  if(wifi.match(phrase).hasMatch()&&about.match(phrase).hasMatch())return Label::None;}
 if(wifi.match(phrase).hasMatch())return Label::Passphrase;
 if(translated==TranslatedLabel::Password||passwordName(phrase))return Label::Password;
 return Label::Secret;
}
// #1941: values a label names beside or below it, on one visual row (`line`, its words in order) and
// the row below it (`below`):
//  - "Label: value" (or "Label :", "Label =", "Label is value"), the label one to four words that
//    name a secret, a password in one of several languages, a Wi-Fi key or a 2FA code. The value ends
//    the row, or reads as a password itself (strongValue) or is quoted, so "Password: must be at least
//    8 characters" stays visible and "Temporary password: Wel2024! (please change it)" does not;
//  - "Label    value" with no colon: a form or router page, the label starting its row and the value
//    ending it at least three characters away; the value has a digit or reads as a password, and a
//    Wi-Fi passphrase may be several words;
//  - "password 'value'" (SQL, .netrc, nmcli): a password word straight before a quoted or strong value;
//  - a label alone on its row, its value alone below it, starting under it (a password manager's
//    field): the value reads as a password, or holds a digit and is eight characters or more;
//  - the scheme after Authorization (Bearer, Basic…) stays visible, its credential is covered;
//  - "密码：value" glued in one word, as recognition reads text with no word spaces;
//  - a hyphen-wrapped inline value ("Mot de passe : Lumiere-" / "Lyon2026!") follows aligned
//    password-shaped continuations onto the line(s) below within the same column (#3789).
QList<QList<int>> labelledMatches(const QList<int>& line,const QList<int>& below,const QList<QString>& plain,const QList<RecognizedWord>& candidates,bool whole=true,const QList<QList<int>>& following={}) {
 QList<QList<int>> out;
 const int n=int(line.size());
 // A row of windows side by side (tiled, or a form beside a terminal) is read whole, for a label and its
 // value a column apart, and also window by window: its parts six characters or more apart, each with
 // the part of the row below that starts under it.
 const auto chunks=[&](const QList<int>& words){
  QList<QList<int>> parts;
  for(int i=0;i<words.size();++i){
   const auto& a=candidates.at(words.at(qMax(0,i-1))).rect;const auto& b=candidates.at(words.at(i)).rect;
   const double glyph=qMax(double(a.width())/qMax<qsizetype>(1,plain.at(words.at(qMax(0,i-1))).size()),double(b.width())/qMax<qsizetype>(1,plain.at(words.at(i)).size()));
   if(parts.isEmpty()||b.left()-a.right()>6*qMax(1.0,glyph))parts.append(QList<int>{});
   parts.last().append(words.at(i));
  }
  return parts;
 };
 const auto endsHyphen=[](const QString& s){
  return s.size()>=2&&(s.endsWith('-')||s.endsWith(QChar(0x2010))||s.endsWith(QChar(0x2011)))&&!s.endsWith(QLatin1String("--"));
 };
 const auto boxOf=[&](const QList<int>& ws){QRect r;for(const int w:ws)r=r.united(candidates.at(w).rect);return r;};
 const QList<QList<int>> nextRows=!following.isEmpty()?following:(!below.isEmpty()?QList<QList<int>>{below}:QList<QList<int>>{});
 if(whole){
  const auto parts=chunks(line);
  if(parts.size()>1){
   const auto under=chunks(below);
   const bool anyHyphen=std::any_of(parts.cbegin(),parts.cend(),[&](const QList<int>& pt){return !pt.isEmpty()&&endsHyphen(plain.at(pt.last()));});
   QList<QList<QList<int>>> nextChunks;
   if(anyHyphen){nextChunks.reserve(nextRows.size());for(const auto& fLine:nextRows)nextChunks.append(chunks(fLine));}
   for(int p=0;p<parts.size();++p){
    const auto& part=parts.at(p);
    const auto& head=candidates.at(part.first()).rect;const double glyph=double(head.width())/qMax<qsizetype>(1,plain.at(part.first()).size());
    const int leftLimit=p>0?boxOf(parts.at(p-1)).right():INT_MIN;
    const int rightLimit=p+1<parts.size()?boxOf(parts.at(p+1)).left():INT_MAX;
    QList<int> beneath;
    for(const auto& u:under){const int left=candidates.at(u.first()).rect.left();if(left>=head.left()-3*glyph&&left<=head.left()+4*glyph){beneath=u;break;}}
    QList<QList<int>> partFollowing;
    if(anyHyphen&&!part.isEmpty()&&endsHyphen(plain.at(part.last()))){
     for(const auto& fChunks:nextChunks){
      for(const auto& u:fChunks){
       const int left=candidates.at(u.first()).rect.left();
       if((leftLimit==INT_MIN||left>leftLimit+glyph)&&(rightLimit==INT_MAX||left<rightLimit-glyph)){partFollowing.append(u);break;}
      }
     }
    }
    out+=labelledMatches(part,beneath,plain,candidates,false,partFollowing);
   }
  }
 }
 const auto text=[&](int i)->const QString&{return plain.at(line.at(i));};
 const auto glyphOf=[&](int w){return double(candidates.at(w).rect.width())/qMax<qsizetype>(1,plain.at(w).size());};
 const auto gapOf=[&](int a,int b){return double(candidates.at(b).rect.left()-candidates.at(a).rect.right())/qMax(1.0,qMax(glyphOf(a),glyphOf(b)));};
 const auto gap=[&](int a,int b){return gapOf(line.at(a),line.at(b));};
 static const QString colons=QStringLiteral(":：=");
 const auto lone=[&](int i){const auto& t=text(i);return t.size()==1&&colons.contains(t.front());};
 const auto ending=[&](const QString& t){return !t.isEmpty()&&colons.contains(t.back());};
 // A passphrase's next word: anything that starts no setting or label of its own (no "=" or ":").
 const auto plainWord=[](const QString& t){return !t.isEmpty()&&!t.contains('=')&&!t.contains(':')&&!t.contains(QChar(0xFF1A));};
 // #3789: when an inline labelled password/secret ends its column chunk with a hyphen ("Mot de passe :
 // Lumiere-" / "Lyon2026!"), follow the hyphen-wrapped continuation onto the aligned line(s) below.
 const auto hyphenTail=[&](int labelStart,int valueStart,int valueEnd,const QString& headValue,Label kind)->std::pair<QList<int>,QString>{
  if(nextRows.isEmpty()||!endsHyphen(text(valueEnd)))return {{},headValue};
  int chunkStart=labelStart;while(chunkStart>0&&gap(chunkStart-1,chunkStart)<=6)--chunkStart;
  const int leftLimit=chunkStart>0?candidates.at(line.at(chunkStart-1)).rect.right():INT_MIN;
  const int rightLimit=valueEnd+1<n?candidates.at(line.at(valueEnd+1)).rect.left():INT_MAX;
  const int labelLeft=candidates.at(line.at(labelStart)).rect.left();
  const int valueLeft=candidates.at(line.at(valueStart)).rect.left();
  QRect prevBox;for(int w=valueStart;w<=valueEnd;++w)prevBox=prevBox.united(candidates.at(line.at(w)).rect);
  int prevWord=line.at(valueEnd);
  double prevGlyph=qMax(1.0,glyphOf(prevWord));
  const QString openClosers=!headValue.isEmpty()&&quoteOpeners().contains(headValue.front())?closingQuotes(headValue.front()):QString();
  QString combined=headValue;
  QList<int> extra;
  int rowIdx=0;
  static const QRegularExpression isoDate(QStringLiteral("^(?:19|20)\\d\\d[-./]\\d{1,2}[-./]\\d{1,2}$")),
   ipv4(QStringLiteral("^\\d{1,3}(?:\\.\\d{1,3}){3}$")),
   punctYear(QStringLiteral("^(?:19|20)\\d\\d[.,;\\)]$")),
   badLead(QStringLiteral("^[-+$#%>]"));
  static const QString tailSymbols=QStringLiteral("!@#$%^&*_+-=?~`|\\");
  for(int step=0;step<3&&combined.size()<120;++step){
   QList<int> chosen;int chosenRow=-1;
   for(int r=rowIdx;r<nextRows.size();++r){
    const auto& fLine=nextRows.at(r);
    if(fLine.isEmpty())continue;
    const QRect rowBox=boxOf(fLine);
    const int rowMaxH=qMax(prevBox.height(),rowBox.height());
    if(rowBox.top()>prevBox.top()&&rowBox.top()-prevBox.top()>2.6*rowMaxH)break;
    for(const auto& u:chunks(fLine)){
     const QRect uBox=boxOf(u);
     if(uBox.top()<=prevBox.top())continue;
     const int maxH=qMax(prevBox.height(),uBox.height());
     if(uBox.top()-prevBox.top()>2.6*maxH||uBox.top()-prevBox.bottom()>1.6*maxH)continue;
     // Compare full row heights with room for ascender/descender differences in tight Tesseract ink boxes
     // (e.g. "Soleil-" at 16 px above "Marseille2026!" at 25 px).
     const int h1=qMax(prevBox.height(),boxOf(line).height()),h2=rowBox.height();
     if(qMin(h1,h2)>0&&qMax(h1,h2)*100>qMin(h1,h2)*180)continue;
     const int uLeft=candidates.at(u.first()).rect.left();
     if(leftLimit!=INT_MIN&&uLeft<=leftLimit+int(prevGlyph))continue;
     if(rightLimit!=INT_MAX&&uLeft>=rightLimit-int(prevGlyph))continue;
     const bool underLabel=uLeft>=labelLeft-int(3*prevGlyph)&&uLeft<=labelLeft+int(4*prevGlyph);
     const bool underValue=uLeft>=valueLeft-int(3*prevGlyph)&&uLeft<=valueLeft+int(4*prevGlyph);
     if(!underLabel&&!underValue)continue;
     chosen=u;chosenRow=r;break;
    }
    if(!chosen.isEmpty())break;
   }
   if(chosen.isEmpty())break;
   int wEnd=0;while(wEnd+1<chosen.size()&&gapOf(chosen.at(wEnd),chosen.at(wEnd+1))<=0.6)++wEnd;
   QString tailText;for(int i=0;i<=wEnd;++i)tailText+=plain.at(chosen.at(i));
   if(tailText.isEmpty()||tailText.size()>80||badLead.match(tailText).hasMatch())break;
   if(tailText.contains('=')||tailText.contains(':')||tailText.contains(QChar(0xFF1A))||tailText.contains('@')||tailText.contains('/'))break;
   if(wEnd+1<chosen.size()&&plain.at(chosen.at(wEnd+1)).size()==1&&colons.contains(plain.at(chosen.at(wEnd+1)).front()))break;
   if(labelKind({plain.at(chosen.first())})!=Label::None)break;
   if(publicValue(tailText)||masked(tailText)||placeholder(tailText))break;
   if(isoDate.match(tailText).hasMatch()||ipv4.match(tailText).hasMatch()||punctYear.match(tailText).hasMatch())break;
   const QString nextCombined=combined+tailText;
   if(publicValue(nextCombined)||placeholder(nextCombined)||masked(nextCombined))break;
   const bool chunkEnds=wEnd==chosen.size()-1;
   const bool strongTail=strongValue(tailText);
   const bool digitTail=hasDigit(tailText);
   bool hasSym=false,innerUpper=false;
   for(qsizetype c=0;c<tailText.size();++c){
    const QChar ch=tailText.at(c);
    if(tailSymbols.contains(ch)||ch==QChar(0x2010)||ch==QChar(0x2011))hasSym=true;
    if(c>0&&ch.isUpper())innerUpper=true;
   }
   const bool closesQuote=!openClosers.isEmpty()&&std::any_of(tailText.cbegin(),tailText.cend(),[&](QChar c){return openClosers.contains(c);});
   const bool accept=strongTail||(chunkEnds&&(digitTail||strongValue(nextCombined)||hasSym||innerUpper||closesQuote||(kind==Label::Passphrase&&tailText.size()>=3)));
   if(!accept)break;
   for(int i=0;i<=wEnd;++i)extra.append(chosen.at(i));
   combined=nextCombined;
   prevBox=QRect();for(int i=0;i<=wEnd;++i)prevBox=prevBox.united(candidates.at(chosen.at(i)).rect);
   prevWord=chosen.at(wEnd);
   prevGlyph=qMax(1.0,glyphOf(prevWord));
   rowIdx=chosenRow+1;
   if(!endsHyphen(tailText)||closesQuote)break;
  }
  return {extra,combined};
 };
 for(int j=0;j<n;++j){
  // A translated label glued to its value: 密码：Summer2024!, Пароль:Crane7Queue, WLAN-Passwort:B3rlin#Netz26.
  {const auto& t=text(j);qsizetype at=-1;for(qsizetype c=1;c+1<t.size()&&at<0;++c)if(t.at(c)==':'||t.at(c)==QChar(0xFF1A))at=c;
   if(at>0){
    const auto head=t.left(at).toLower();
    bool matched=translatedLabelKind({head})!=TranslatedLabel::None;
    if(!matched){
     int low=j;while(low>qMax(0,j-4)&&!ending(text(low-1))&&!lone(low-1)&&gap(low-1,low)<=2.5)--low;
     for(int i=low;i<j&&!matched;++i){
      QStringList words;for(int x=i;x<j;++x)words.append(text(x).toLower());
      words.append(head);
      matched=translatedLabelKind(words)!=TranslatedLabel::None;
     }
    }
    if(matched){
     const auto value=t.mid(at+1);
     if(secretValue(value,true)&&!publicValue(value)&&(j==n-1||strongValue(value)))out.append(QList<int>{line.at(j)});
     continue;
    }}}
  if(lone(j))continue;
  // A right-to-left label (סיסמה:, كلمة المرور:) reads its value on its left: the word just left of it,
  // which ends the row or its window's part of it, or reads as a password.
  {const auto rtl=[&](int i){const auto& t=text(i);return std::any_of(t.cbegin(),t.cend(),[](QChar c){const auto d=c.direction();return d==QChar::DirR||d==QChar::DirAL;});};
   if(rtl(j)&&(j==0||!rtl(j-1))){
    int end=j;while(end+1<n&&end-j<2&&rtl(end+1)&&gap(end,end+1)<=2.5)++end;
    bool named=false;Label kind=Label::None;
    for(int e=end;e>=j&&!named;--e){QStringList words;for(int w=j;w<=e;++w)words.append(text(w));kind=labelKind(words);named=kind!=Label::None&&kind!=Label::Secret;}
    // Its colon read as a word of its own (": סיסמה") is punctuation, not the value.
    int v=j-1;if(v>=0&&lone(v))--v;
    if(named&&v>=0&&!rtl(v)&&gap(v,j)<=16){
     const auto& value=text(v);
     if(secretValue(value,true)&&!publicValue(value)&&(v==0||gap(v-1,v)>6||strongValue(value)))out.append(QList<int>{line.at(v)});
    }
    // A label with nothing on its left is alone on its row: read as any label, for its value below.
    if(named&&v>=0)continue;
   }}
  // A Wi-Fi passphrase assigned in one word, its other words after it (wpa_passphrase=correct horse
  // battery staple): the words to the end of the row.
  {static const QRegularExpression assigned(QStringLiteral("^[\"']?([A-Za-z_][A-Za-z0-9_.-]{1,63})[\"']?[=:][\"']?[^\\s]+$"));
   const auto m=assigned.match(text(j));
   if(m.hasMatch()&&j+1<n&&labelKind({m.captured(1)})==Label::Passphrase){
    // Up to a WPA passphrase's 63 characters.
    int ext=j,chars=int(text(j).size());while(ext+1<n&&chars+text(ext+1).size()<=80&&gap(ext,ext+1)<=2.5&&plainWord(text(ext+1)))chars+=int(text(++ext).size())+1;
    if(ext==n-1){QList<int> words;for(int w=j;w<=ext;++w)words.append(line.at(w));out.append(words);}
    continue;}}
  // The longest label first, so "Wi-Fi Password" starts its row; the words before the last never end
  // with a colon of their own ("User: bob Password:" is two labels).
  // A label's words are one phrase: a word space apart, never a column (a tiled window beside it).
  int lowest=j;while(lowest>qMax(0,j-4)&&!ending(text(lowest-1))&&!lone(lowest-1)&&gap(lowest-1,lowest)<=2.5)--lowest;
  int start=-1;Label kind=Label::None;bool isTranslated=false;
  for(int i=lowest;i<=j&&start<0;++i){
   QStringList words;for(int w=i;w<=j;++w)words.append(text(w));
   if((kind=labelKind(words,&isTranslated))!=Label::None)start=i;
  }
  if(start<0)continue;
  // French puts a space before ":", which OCR can glue to the value ("Mot de passe du Wi-Fi :N1ce!Box26").
  const bool gluedColon=isTranslated&&!ending(text(j))&&j+1<n&&text(j+1).size()>1&&(text(j+1).front()==':'||text(j+1).front()==QChar(0xFF1A))&&text(j+1).at(1)!=':';
  const bool colon=ending(text(j))||(j+1<n&&lone(j+1))||gluedColon;
  int k=j+1+(j+1<n&&lone(j+1)?1:0);
  bool connector=false;
  if(!colon&&k<n&&(text(k).compare(QLatin1String("is"),Qt::CaseInsensitive)==0||text(k).compare(QLatin1String("was"),Qt::CaseInsensitive)==0)){connector=true;++k;}
  const bool numeric=kind!=Label::Secret;
  if(k>=n){
   // A label alone on its row, its value alone on the row below, starting under it: a field's label of
   // words (Password, Client secret, Wi-Fi password), not a sentence naming a setting ("Set secret
   // MAPBOX_SECRET_TOKEN"), and a field's value, not a prompt or a command.
   // The label starts its row, after lone punctuation at most (":" "סיסמה").
   bool leading=true;for(int w=0;w<start;++w)leading=leading&&lone(w);
   if(!leading||connector||below.isEmpty()||below.size()>(kind==Label::Secret?2:4))continue;
   {static const QRegularExpression word(QStringLiteral("^[\"'(]?(?:[A-Za-z][a-z]*|[A-Z]{2,4}[0-9]?)(?:[-'][A-Za-z][a-z]*)*[)\"']?[:\uFF1A]?$"));
    bool natural=true;for(int w=start;w<n;++w)natural=natural&&(word.match(text(w)).hasMatch()||lone(w));
    // A translated label is a field's label too (Hasło:, Mật khẩu, Contraseña Wi-Fi:), in either order.
    {static const QString lead=QStringLiteral("\"'`“‘([{+-:："),trail=QStringLiteral(":：=\"'`”’)]}");
     QStringList words;for(int w=start;w<n;++w)if(!lone(w)){auto t=text(w);while(!t.isEmpty()&&colons.contains(t.back()))t.chop(1);while(!t.isEmpty()&&colons.contains(t.front()))t.remove(0,1);qsizetype a=0,b=t.size();while(a<b&&lead.contains(t.at(a)))++a;while(b>a&&trail.contains(t.at(b-1)))--b;t=t.mid(a,b-a);if(!t.isEmpty())words.append(t.toLower());}
     natural=natural||translatedLabelKind(words)!=TranslatedLabel::None;}
    // ...or a setting with nothing after its "=" or ":", its value on the next row (POSTMARK_SERVER_TOKEN=).
    static const QRegularExpression setting(QStringLiteral("^[+-]?[\"']?[A-Za-z_][A-Za-z0-9_.-]*[\"']?[=:]$"));
    natural=natural||(start==n-1&&setting.match(text(start)).hasMatch());
    for(const auto c:text(start))if(c.direction()==QChar::DirR||c.direction()==QChar::DirAL||c.script()==QChar::Script_Han||c.script()==QChar::Script_Cyrillic||c.script()==QChar::Script_Greek||c.script()==QChar::Script_Hiragana||c.script()==QChar::Script_Katakana||c.script()==QChar::Script_Hangul||c.script()==QChar::Script_Devanagari){natural=true;break;}
    static const QRegularExpression prompt(QStringLiteral("(?:^[\\w.-]+@[\\w.-]+:|[$#%>]$)"));
    if(!natural||prompt.match(plain.at(below.first())).hasMatch())continue;}
   QRect label;for(const int w:line)label=label.united(candidates.at(w).rect);
   const auto& first=candidates.at(below.first()).rect;const double glyph=glyphOf(line.at(start));
   if(first.left()<label.left()-3*glyph||first.left()>label.left()+4*glyph||first.top()<label.bottom()-label.height()/3||first.top()-label.bottom()>3.5*label.height())continue;
   bool together=true;for(int b=1;b<below.size();++b)together=together&&gapOf(below.at(b-1),below.at(b))<=2.5;
   QStringList words;for(const int w:below)words.append(plain.at(w));
   const auto value=words.join(' ');
   if(!together||ending(words.last())||!secretValue(value,numeric)||publicValue(words.first()))continue;
   const bool tokenish=value.size()>=16&&tokenPiece(value)&&hasDigit(value);
   if(strongValue(words.first())||(hasDigit(value)&&value.size()>=8)||(kind==Label::Passphrase&&value.size()>=8)||tokenish)out.append(below);
   else if(below.size()==1){
    // #3779: a stacked "Passcode" label above a 4-12 digit or alphanumeric meeting passcode (e.g. 482913).
    QString labelLower;for(int w=start;w<n;++w)labelLower+=text(w).toLower()+' ';
    const auto bare=bareValue(words.first());
    static const QRegularExpression year(QStringLiteral("^(?:19|20)\\d\\d$")),codeVal(QStringLiteral("^[A-Za-z0-9_-]{4,32}$"));
    if(labelLower.contains(QLatin1String("passcode"))&&hasDigit(bare)&&codeVal.match(bare).hasMatch()&&!year.match(bare).hasMatch())out.append(below);
   }
   continue;
  }
  int last=k;while(last+1<n&&gap(last,last+1)<=0.6)++last;
  // A quoted value runs to its closing quote, however many words it holds ("Red7fox blue jay" today; CodeRabbit
  // on #1952), at most eight words on.
  bool quotedSpan=quotedValue(text(k));
  {const auto& t=text(k);
   if(!t.isEmpty()&&quoteOpeners().contains(t.front())&&!quotedValue(t)){
    if(const int w=closingWord(text,n,k,0,t.front());w>=0){last=qMax(last,w);quotedSpan=true;}
   }}
  // Authorization: Bearer <token>: the scheme stays visible.
  {QString letters;for(const auto c:text(j))if(c.isLetter())letters+=c.toLower();
   static const QSet<QString> schemes{"bearer","basic","token","bot","digest","negotiate"};
   if(letters==QLatin1String("authorization")&&k+1<n&&schemes.contains(bareValue(text(k)).toLower())){
    ++k;last=k;while(last+1<n&&gap(last,last+1)<=0.6)++last;
    QString value;for(int w=k;w<=last;++w)value+=text(w);
    // A credential's shape: sixteen characters or more with a digit, or one that reads as a password
    // ("Bearer TODO", "Bearer us-east-1" and an identifier are none).
    const auto bare=bareValue(value);
    if(secretValue(value)&&!shownValue(value)&&((bare.size()>=16&&hasDigit(bare))||strongValue(value))){QList<int> words;for(int w=k;w<=last;++w)words.append(line.at(w));out.append(words);}
    continue;}}
  // A Wi-Fi passphrase of several words runs to the end of its row (correct horse battery staple), and so
  // does a password a form's row shows far from its label ("Password      tuna salad 77").
  const bool far=!colon&&!connector&&start==0&&gap(k-1,k)>=3;
  if(kind==Label::Passphrase||(far&&kind==Label::Password)){int ext=last,chars=0;for(int w=k;w<=last;++w)chars+=int(text(w).size())+1;while(ext+1<n&&chars+text(ext+1).size()<=80&&gap(ext,ext+1)<=2.5&&plainWord(text(ext+1)))chars+=int(text(++ext).size())+1;if(ext==n-1||gap(ext,ext+1)>6)last=ext;}
  QStringList words;for(int w=k;w<=last;++w)words.append(text(w));
  if(gluedColon&&!words.isEmpty()&&words.first().size()>1)words.first().remove(0,1);
  const auto value=words.join(' ');
  const auto& firstVal=words.first();
  // A value that is code reading the secret from elsewhere (std::env::var("DB_PASSWORD"), getPassword()) shows none.
  // A qualified call, a call on a quoted name, or an empty call; "pass(with-parentheses)" is a password.
  // The whole value: "getPassword()Crane7!" is a password (Sol on #1952).
  {static const QRegularExpression code(QStringLiteral("^(?:[A-Za-z_$][A-Za-z0-9_$]*(?:(?:::|\\.)[A-Za-z_$][A-Za-z0-9_$]*)+\\((?:\"[^\"]*\"|'[^']*'|`[^`]*`|[^()\"'`]*)\\)|[A-Za-z_$][A-Za-z0-9_.:$]*\\((?:\"[^\"]*\"|'[^']*'|`[^`]*`)?\\))[?!;,]*$"));if(code.match(value).hasMatch())continue;}
  const double space=gap(k-1,k);
  // A value ends its row, or a window's part of it: the next word is a column away.
  const bool ends=last==n-1||gap(last,last+1)>6;
  const bool canWrap=ends&&!quotedSpan&&(colon||connector||(start==0&&space>=3&&space<=80));
  const auto [extra,fullValue]=canWrap?hyphenTail(start,k,last,value,kind):std::pair<QList<int>,QString>{{},value};
  const QString& judged=extra.isEmpty()?value:fullValue;
  bool ok=false;
  if(colon||connector){
   // A value a column away belongs to the label only in a form's own row (the label starts it, the
   // value ends it): a tiled window beside it is not its value.
   const bool row=start==0&&ends&&space<=80;
   // The label is the setting's name for #1940's exemptions (a type after "api_key:", a token count).
   QStringList named;for(int w=start;w<=j;++w)named.append(text(w));
   auto name=named.join('_');while(!name.isEmpty()&&colons.contains(name.back()))name.chop(1);
   const bool declared=(text(j).endsWith(':')||(j+1<n&&text(j+1)==QLatin1String(":"))||gluedColon)&&!quotedValue(firstVal);
   static const QRegularExpression sepWord(QStringLiteral("^[|\u00B7\u2022\u2014\u2013/]$")),codeVal(QStringLiteral("^[A-Za-z0-9_-]{4,32}$")),yearVal(QStringLiteral("^(?:19|20)\\d\\d$"));
   const auto bareInline=bareValue(firstVal);
   const bool inlineCode=name.contains(QLatin1String("passcode"),Qt::CaseInsensitive)&&words.size()==1&&last+1<n&&(sepWord.match(text(last+1)).hasMatch()||text(last+1).startsWith('('))&&hasDigit(bareInline)&&codeVal.match(bareInline).hasMatch()&&!yearVal.match(bareInline).hasMatch();
   if(space<=16||row)ok=secretValue(judged,numeric,name,declared)&&(connector?strongValue(extra.isEmpty()?firstVal:judged):(ends||strongValue(firstVal)||quotedSpan||inlineCode));
  }else if(start==0&&ends&&space>=3&&space<=80){
   static const QString lead=QStringLiteral("\"'`“‘([{+-:："),trail=QStringLiteral(":：=\"'`”’)]}");
   QStringList cleaned;
   for(const auto& w:words){qsizetype a=0,b=w.size();while(a<b&&lead.contains(w.at(a)))++a;while(b>a&&trail.contains(w.at(b-1)))--b;if(b>a)cleaned.append(w.mid(a,b-a).toLower());}
   const bool siblingLabel=translatedLabelKind(cleaned)!=TranslatedLabel::None;
   ok=!siblingLabel&&secretValue(judged,numeric)&&(hasDigit(judged)||strongValue(judged)||(kind==Label::Passphrase&&judged.size()>=8));
  }else if(space<3&&(kind==Label::Password||kind==Label::Passphrase)){
   // Only a password word itself (password, passwd, Passwort…), not a key or token named in prose.
   static const QSet<QString> inlineWords{"password","passwd","passcode","passphrase","psk"};
   const auto word=bareValue(text(j)).toLower();
   if(inlineWords.contains(word)||translatedPasswords().contains(word))ok=secretValue(quotedSpan?value:firstVal,true)&&(quotedSpan||strongValue(firstVal));
   // A quoted value keeps its span to the closing quote; otherwise the value word and what is glued to it.
   if(ok&&!quotedSpan){last=k;while(last+1<n&&gap(last,last+1)<=0.6)++last;}
  }
  // The whole value, outer quotes and their spaces off, is checked too ("„12.3.4“", "« TODO »"; Sol on #1969).
  if(!ok||publicValue(firstVal)||publicValue(bareValue(judged)))continue;
  QList<int> cover;for(int w=k;w<=last;++w)cover.append(line.at(w));
  cover+=extra;
  out.append(cover);
 }
 return out;
}
// #1941: passwords and tokens in a command's flags: --password=…, --token …, -Dspring.datasource.password=…
// on any command (a flag that names a secret, not one about it: --password-stdin, --token-ttl); -p…
// after the MySQL clients, -p after sshpass and a registry login, -a after redis-cli, -P after sqlcmd,
// -w after the LDAP tools, -U user%password after smbclient, -u user:password after curl and wget; a
// kubeadm bootstrap token; and the values of a Cookie or Set-Cookie header.
QList<QList<int>> commandMatches(const QList<int>& line,const QList<QString>& plain,const QList<RecognizedWord>& candidates) {
 QList<QList<int>> out;
 const int n=int(line.size());
 const auto text=[&](int i)->const QString&{return plain.at(line.at(i));};
 const auto glyphOf=[&](int i){const int w=line.at(i);return double(candidates.at(w).rect.width())/qMax<qsizetype>(1,plain.at(w).size());};
 const auto gap=[&](int a,int b){return double(candidates.at(line.at(b)).rect.left()-candidates.at(line.at(a)).rect.right())/qMax(1.0,qMax(glyphOf(a),glyphOf(b)));};
 const auto flagName=[](const QString& name){
  static const QSet<QString> about{"stdin","prompt","fd","cmd","command","helper","from","input","interactive","askpass","store","cache"};
  if(!secretName(name))return false;
  const auto parts=name.toLower().split(QRegularExpression(QStringLiteral("[^a-z0-9]+")),Qt::SkipEmptyParts);
  return parts.isEmpty()||!about.contains(parts.last());
 };
 // A value opened with a quote runs on through the words to the one that closes it (--password='correct
 // horse battery staple'), at most eight words further (Sol on #1952).
 const auto quoteEnd=[&](int i,qsizetype from){
  const auto& t=text(i);if(from>=t.size())return i;
  const QChar open=t.at(from);if(!quoteOpeners().contains(open))return i;
  // A closing quote is one not escaped with a backslash ("orchard\" lantern stone"); closingWord says which (#1964).
  // The opener's own closer may sit past an operator inside the quotes ('red & lantern'), but a fallback
  // closer in this command wins over one in the next ("river” … && printf "%s"; Sol on #1969).
  static const QSet<QString> separators{"|","||","&&",";","&"};
  int stop=i+1;while(stop<n&&!separators.contains(text(stop)))++stop;
  const int own=closingWordIn(text,n,i,from,closingQuotes(open)),fallback=closingWordIn(text,stop,i,from,fallbackQuotes(open));
  if(own>=0&&(own<stop||fallback<0))return own;
  return fallback>=0?fallback:i;
 };
 const auto cover=[&](int i,int last=-1){QList<int> words;for(int w=i;w<=qMax(i,last);++w)words.append(line.at(w));out.append(words);};
 // The value from offset `from` of word i through word `last`, as one string (a quoted passphrase is judged whole).
 const auto valueOf=[&](int i,qsizetype from,int last){QString value=text(i).mid(from);for(int w=i+1;w<=last;++w)value+=' '+text(w);return value;};
 // A flag's value. A password flag says what its argument is, so any value counts but one public by its
 // shape (a hash, a public key, a version); a token or secret flag's value also has a secret's shape: it
 // reads as a password, is quoted, or has a digit and eight characters or more (Sol on #1952).
 const auto flagValue=[](const QString& value,bool password,bool closed=false){
  // A run of mask characters among other words is part of the password ("River7 **** orchard"); masking shows only
  // where the value is masks alone (Sol on #1952).
  if(password){
   if(value.contains(' ')){static const QRegularExpression masks(QStringLiteral("[*\u2022\u00B7\u25CF]{4,}|[Xx]{6,}"));auto rest=value;rest.remove(masks);if(bareValue(rest).simplified().size()>=4)return !publicValue(value);}
   return secretValue(value,true)&&!publicValue(value);
  }
  const auto bare=bareValue(value);
  // closed: the value's closing quote was found (a mixed “…" pair quotedValue doesn't take; Sol on #1969).
  return secretValue(value)&&!shownValue(value)&&(strongValue(value)||closed||quotedValue(value)||(bare.size()>=8&&hasDigit(bare)));
 };
 // Long flags and Java system properties, on any command.
 for(int i=0;i<n;++i){
  const auto& t=text(i);
  QString name;
  if(t.startsWith(QLatin1String("--"))&&t.size()>3)name=t.mid(2);
  else if(t.startsWith(QLatin1String("-D"))&&t.contains('='))name=t.mid(2);
  else continue;
  const auto eq=name.indexOf('=');
  const int dashes=2;
  // A quoted value that fails as a whole keeps the cover its first word earns alone (Sol on #1969).
  if(eq>0){const auto key=name.left(eq);const int last=quoteEnd(i,dashes+eq+1);
   const auto ok=[&](int to){const auto value=valueOf(i,dashes+eq+1,to);return passwordName(key)?flagValue(value,true):secretValue(value);};
   if(flagName(key)){if(ok(last))cover(i,last);else if(last>i&&ok(i))cover(i);}continue;}
  if(i+1<n&&flagName(name)&&!text(i+1).startsWith('-')&&gap(i,i+1)<=3){const int last=quoteEnd(i+1,0);
   const bool closed=!text(i+1).isEmpty()&&quoteOpeners().contains(text(i+1).front())&&(last>i+1||closingWord(text,i+2,i+1,0,text(i+1).front())==i+1);
   if(flagValue(valueOf(i+1,0,last),passwordName(name),closed))cover(i+1,last);else if(last>i+1&&flagValue(text(i+1),passwordName(name)))cover(i+1);}
 }
 // Short flags, after the command that reads them.
 struct Short {QStringList commands;QString flag;bool glued;bool spaced;bool login=false;};
 static const QList<Short> shorts{
  {{"mysql","mysqldump","mysqladmin","mysqlimport","mysqlcheck","mysqlshow","mysqlpump","mysqlsh","mariadb","mariadb-dump","mariadb-admin","mariadb-import","mariadb-check"},"-p",true,false},
  {{"sshpass"},"-p",true,true},
  {{"docker","podman","nerdctl","buildah","skopeo","helm","oras","crane","regctl"},"-p",false,true,true},
  {{"redis-cli","keydb-cli","valkey-cli"},"-a",true,true},
  {{"sqlcmd","bcp","osql"},"-P",true,true},
  {{"ldapsearch","ldapadd","ldapmodify","ldapdelete","ldapwhoami","ldappasswd","ldapcompare"},"-w",true,true},
 };
 static const QSet<QString> ends{"|","||","&&",";","&"};
 static const QRegularExpression flagWord(QStringLiteral("^--?[A-Za-z][A-Za-z0-9-]*$"));
 // Each word's command segment ends at the next |, &&, ; or &, found once for the row (Sol on #1952); every word may
 // start a command, so "sshpass -p … curl -u …" checks both.
 QList<int> segmentEnd(n+1,n);for(int i=n-1;i>=0;--i)segmentEnd[i]=ends.contains(text(i))?i:segmentEnd.at(i+1);
 static const QSet<QString> known{"mysql","mysqldump","mysqladmin","mysqlimport","mysqlcheck","mysqlshow","mysqlpump","mysqlsh","mariadb","mariadb-dump","mariadb-admin","mariadb-import","mariadb-check","sshpass","docker","podman","nerdctl","buildah","skopeo","helm","oras","crane","regctl","redis-cli","keydb-cli","valkey-cli","sqlcmd","bcp","osql","ldapsearch","ldapadd","ldapmodify","ldapdelete","ldapwhoami","ldappasswd","ldapcompare","smbclient","rpcclient","smbcacls","smbget","net","curl","wget","xh","http","https","httpie","lftp","aria2c"};
 for(int c=0;c<n;++c){
  const auto command=text(c).mid(text(c).lastIndexOf('/')+1).toLower();
  if(!known.contains(command))continue;
  const int end=segmentEnd.at(c+1);
  for(const auto& s:shorts){
   if(!s.commands.contains(command))continue;
   bool login=!s.login;for(int i=c+1;i<end;++i)login=login||text(i)==QLatin1String("login");
   if(!login)continue;
   for(int i=c+1;i<end;++i){
    const auto& t=text(i);
    if(s.glued&&t.size()>s.flag.size()&&t.startsWith(s.flag)){const int last=quoteEnd(i,s.flag.size());if(flagValue(valueOf(i,s.flag.size(),last),true))cover(i,last);}
    // The flag takes a value, so one starting with a dash is the password ("-p -ucy=&Qg…"), unless it reads
    // as another flag.
    else if(s.spaced&&t==s.flag&&i+1<end&&!flagWord.match(text(i+1)).hasMatch()){const int last=quoteEnd(i+1,0);if(flagValue(valueOf(i+1,0,last),true))cover(i+1,last);}
   }
  }
  // user%password (smbclient) and user:password (curl, wget).
  static const QSet<QString> percent{"smbclient","rpcclient","smbcacls","smbget","net"},colon{"curl","wget","xh","http","https","httpie","lftp","aria2c"};
  const bool p=percent.contains(command),q=colon.contains(command);
  if(!p&&!q)continue;
  for(int i=c+1;i<end;++i){
   const auto& t=text(i);
   const QChar sep=p?QChar('%'):QChar(':');
   // The password judged whole, through its closing quote: "alice:'red blue lantern'" (Sol on #1969).
   const auto pair=[&](QString word){while(!word.isEmpty()&&quoteOpeners().contains(word.front()))word.remove(0,1);const auto at=word.indexOf(sep);// A URL (http://…) is no user:password; a // inside the password is part of it (Sol on #1969).
   return at>0&&!word.left(at).contains(QLatin1String("//"))&&!word.mid(at+1).startsWith(QLatin1String("//"))&&!word.startsWith(QLatin1String("data:"))&&flagValue(word.mid(at+1),true);};
   const bool flag=p?(t==QLatin1String("-U")||t==QLatin1String("--user")):(t==QLatin1String("-u")||t==QLatin1String("--user"));
   // The quote may open the argument or the password after the separator (curl -u alice:'orchard lantern', #1964).
   const auto quoted=[&](int w,qsizetype base){const auto& word=text(w);if(base<word.size()&&quoteOpeners().contains(word.at(base)))return quoteEnd(w,base);const auto at=word.indexOf(sep,base);return at>=0&&at+1<word.size()&&quoteOpeners().contains(word.at(at+1))?quoteEnd(w,at+1):w;};
   if(flag&&i+1<end){const int last=quoted(i+1,0);if(pair(valueOf(i+1,0,last)))cover(i+1,last);}
   else if(!flag&&(t.startsWith(p?QLatin1String("-U"):QLatin1String("-u"))||t.startsWith(QLatin1String("--user=")))&&t.size()>2){
    const qsizetype base=t.startsWith(QLatin1String("--user="))?7:2;const int last=quoted(i,base);if(pair(valueOf(i,base,last)))cover(i,last);}
  }
 }
 // A kubeadm bootstrap token (six and sixteen lowercase letters and digits), on a line that names
 // kubeadm or a token.
 {static const QRegularExpression bootstrap(QStringLiteral("^[\"']?[a-z0-9]{6}\\.[a-z0-9]{16}[\"',;]*$"));
  bool context=false;for(int i=0;i<n;++i){const auto t=text(i).toLower();context=context||t.contains(QLatin1String("kubeadm"))||t.contains(QLatin1String("token"));}
  if(context)for(int i=0;i<n;++i)if(bootstrap.match(text(i)).hasMatch())cover(i);}
 // A Cookie or Set-Cookie header: each value of 16 characters or more of letters and digits.
 if(n>1){
  // The header's name, after a direction marker of its own or in its word ("> Cookie:", ">Cookie:").
  const int at=n>2&&(text(0)==QLatin1String(">")||text(0)==QLatin1String("<"))?1:0;
  auto head=text(at).toLower();while(!head.isEmpty()&&(head.front()=='<'||head.front()=='>'))head.remove(0,1);
  if(head==QLatin1String("cookie:")||head==QLatin1String("set-cookie:")){
   static const QRegularExpression pair(QStringLiteral("^[A-Za-z0-9_.$-]{1,64}=(.+)$"));
   const auto cookie=[](QString value){
    while(!value.isEmpty()&&(value.back()==';'||value.back()==','||value.back()=='"'))value.chop(1);
    if(!value.isEmpty()&&value.front()=='"')value.remove(0,1);
    const auto alnum=std::count_if(value.cbegin(),value.cend(),[](QChar c){return c.isLetterOrNumber();});
    // A session value is opaque: a digit, or both cases (KgmBntgvfRQhGHgdKW).
    const bool upper=std::any_of(value.cbegin(),value.cend(),[](QChar c){return c.isUpper();}),lower=std::any_of(value.cbegin(),value.cend(),[](QChar c){return c.isLower();});
    return value.size()>=16&&alnum*10>=value.size()*9&&(hasDigit(value)||(upper&&lower))&&std::any_of(value.cbegin(),value.cend(),[](QChar c){return c.isLetter();})&&secretValue(value)&&!shownValue(value);
   };
   for(int i=at+1;i<n;++i){
    const auto m=pair.match(text(i));
    if(m.hasMatch()&&cookie(m.captured(1)))cover(i);
    else if(text(i).endsWith('=')&&i+1<n&&gap(i,i+1)<=0.6&&cookie(text(i+1))){cover(i);cover(i+1);}
   }
  }
 }
 return out;
}
// #1941: 2FA and wallet secrets shown for setting up or keeping:
//  - a TOTP setup key: base32 (A to Z and 2 to 7, one case, = padding) of 16 characters or more with
//    two digits, as one word or groups ("JBSW Y3DP EHPK 3PXP"), with a word about a key, secret, setup,
//    authenticator, 2FA, OTP or scanning before it on its row or on one of the two rows above; and
//    its wrapped remainder on the row below;
//  - recovery or backup codes, under a row that says so: each code-shaped word (groups of letters and
//    digits joined by dashes, four digits or more, eight letters and digits or more with both) on the
//    rows below, until a row holds more other words than codes. A few rows of sentences may stand
//    between the two when what follows looks like codes by itself;
//  - a seed phrase written as numbered words: 1. to 12. (or up to 24.), each a lowercase word of three
//    to eight letters as BIP39's are, nearly all of the numbers there (eight under a heading about a
//    recovery, seed or secret phrase).
QList<QList<int>> twoFactorMatches(const QMap<int,QList<int>>& lines,const QList<QString>& plain,const QList<RecognizedWord>& candidates) {
 QList<QList<int>> out;
 const auto keys=lines.keys();
 const auto lineText=[&](int k){QStringList words;for(const int w:lines[keys.at(k)])words.append(plain.at(w));return words.join(' ');};
 const auto boxOf=[&](int k){QRect r;for(const int w:lines[keys.at(k)])r=r.united(candidates.at(w).rect);return r;};
 const auto glyphOf=[&](int w){return double(candidates.at(w).rect.width())/qMax<qsizetype>(1,plain.at(w).size());};
 const auto gapOf=[&](int a,int b){return double(candidates.at(b).rect.left()-candidates.at(a).rect.right())/qMax(1.0,qMax(glyphOf(a),glyphOf(b)));};
 // Whether row `b` follows row `a` in one block: below it, within about three of its heights.
 const auto follows=[&](int a,int b){const auto above=boxOf(a),under=boxOf(b);return under.top()>above.top()&&under.top()-above.bottom()<=3*qMax(above.height(),under.height());};
 // Setup keys.
 {static const QRegularExpression upper(QStringLiteral("^[A-Z2-7]{2,}=*$")),lower(QStringLiteral("^[a-z2-7]{2,}=*$"));
  static const QRegularExpression anchor(QStringLiteral("(?:\\b(?:key|secret|setup|totp|authenticator|2fa|mfa|otp|scan|manual|manually)\\b|two[- ]factor)"),QRegularExpression::CaseInsensitiveOption);
  // Words that name a setup key outright: then a key of letters alone counts too (base32 can hold no digit).
  static const QRegularExpression named(QStringLiteral("(?:setup key|secret key|enter (?:this|the) (?:key|code)|manual(?:ly)? entry|\\btotp\\b|authenticator|\\b2fa\\b|two[- ]factor)"),QRegularExpression::CaseInsensitiveOption);
  // A row that is a key's groups alone, not long enough by itself, waits for the row below (two groups of four
  // on each of two rows; Sol on #1952).
  struct Pending {int row=-2;QList<int> words;QString run;const QRegularExpression* shape=nullptr;bool anchored=false,strong=false;} pending;
  int previous=-2;const QRegularExpression* previousCase=nullptr;
  // Two digits, or one in a key printed in six groups or more, or none beside words that name a setup key. A key
  // with fewer than two digits is in capitals, as one word or groups of one length: lowercase words fit the
  // base32 alphabet too ("notes cluster track please…").
  const auto passes=[&](const QList<int>& words,bool strong){
   QString run;QSet<qsizetype> sizes;for(const int w:words){run+=plain.at(w);sizes.insert(plain.at(w).size()-plain.at(w).count('='));}
   const bool even=words.size()==1||(sizes.size()<=2&&std::all_of(sizes.cbegin(),sizes.cend(),[](qsizetype n){return n>=3&&n<=8;}));
   // #1975: unless the groups are a key's groups of one width (the last may be shorter), digits count
   // inside a group that holds letters too: a number of its own between lowercase words is prose's ("A
   // blank key, or one longer than 255 characters", "scan pages 2345 from book"), while "jbsw 2345 hpkp
   // xpab" keeps its digit group (Sol S2 and S15 on #1976).
   bool uniform=words.size()>1;
   // Widths without base32's "=" padding, as above.
   const auto width=[&](int k){const auto& t=plain.at(words.at(k));return t.size()-t.count('=');};
   for(int k=1;uniform&&k<words.size();++k){const auto a=width(0),b=width(k);uniform=a>=3&&a<=8&&(b==a||(k==words.size()-1&&b<a));}
   int digits=0;for(const int w:words){const auto& t=plain.at(w);if(words.size()==1||uniform||std::any_of(t.cbegin(),t.cend(),[](QChar c){return c.isLetter();}))digits+=int(std::count_if(t.cbegin(),t.cend(),[](QChar c){return c.isDigit();}));}
   const int letters=int(std::count_if(run.cbegin(),run.cend(),[](QChar c){return c.isLetter();}));
   if(run.size()<16||letters<8)return false;
   if(digits>=2)return true;
   const bool capitals=std::none_of(run.cbegin(),run.cend(),[](QChar c){return c.isLower();});
   return capitals&&even&&((digits==1&&words.size()>=6)||strong);
  };
  for(int k=0;k<keys.size();++k){
   const auto& line=lines[keys.at(k)];bool found=false;
   const auto words0=[&](int from,int to){QList<int> out;for(int w=from;w<=to;++w)out.append(line.at(w));return out;};
   // The rows above that give context, read once for the row.
   QString above;for(int r=qMax(0,k-2);r<k;++r)if(follows(r,k)||r==k-1)above+=lineText(r)+' ';
   const bool aboveAnchor=anchor.match(above).hasMatch(),aboveNamed=named.match(above).hasMatch();
   bool lineAnchor=false,lineNamed=false;QString last,before;
   // Context word by word, with the two words before it ("enter this key").
   const auto note=[&](const QString& t){const auto phrase=before+' '+last+' '+t;lineAnchor=lineAnchor||anchor.match(phrase).hasMatch();lineNamed=lineNamed||named.match(phrase).hasMatch();before=last;last=t;};
   for(int i=0;i<line.size();){
    const auto& word=plain.at(line.at(i));
    const QRegularExpression* shape=upper.match(word).hasMatch()?&upper:lower.match(word).hasMatch()?&lower:nullptr;
    if(!shape){
     note(word);++i;continue;}
    int j=i;QString run=word;
    while(j+1<line.size()&&gapOf(line.at(j),line.at(j+1))<=2.5&&shape->match(plain.at(line.at(j+1))).hasMatch()){++j;run+=plain.at(line.at(j));}
    // Words naming the key inside the run ("ENTER THIS KEY JBSW …") are context: the key starts after them.
    // ...unless the whole run is already a key with the context before it ("Setup key:" then "JBSW SCAN HPKP XPAB").
    if(!((lineAnchor||aboveAnchor)&&passes(words0(i,j),lineNamed||aboveNamed)))
    {int cut=-1;for(int w=i;w<j;++w){QString phrase;for(int x=qMax(i,w-2);x<=w;++x)phrase+=(phrase.isEmpty()?QString():QStringLiteral(" "))+plain.at(line.at(x));const auto a=anchor.match(phrase),b=named.match(phrase);if((a.hasMatch()&&a.capturedEnd()==phrase.size())||(b.hasMatch()&&b.capturedEnd()==phrase.size()))cut=w;}
     if(cut>=i){for(int w=i;w<=cut;++w)note(plain.at(line.at(w)));i=cut+1;continue;}}
    QList<int> words;for(int w=i;w<=j;++w)words.append(line.at(w));
    const bool anchored=lineAnchor||aboveAnchor,strong=lineNamed||aboveNamed;
    const bool whole=i==0&&j==line.size()-1;
    // The remainder a wrap left of the key above: the row's words alone, under it.
    const bool remainder=previous==k-1&&previousCase==shape&&whole&&run.size()>=4&&follows(k-1,k);
    bool taken=false;
    if(anchored&&passes(words,strong)){out.append(words);found=true;previousCase=shape;taken=true;}
    else if(remainder){out.append(words);found=true;taken=true;}
    else if(whole&&pending.row==k-1&&pending.shape==shape&&follows(k-1,k)&&pending.anchored&&passes(pending.words+words,pending.strong)){
     out.append(pending.words+words);found=true;previousCase=shape;taken=true;}
    else if(whole&&run.size()>=4){pending={k,words,run,shape,anchored,strong};}
    // Words of a run that is no key are context like any other ("enter this key JBSW …"; Sol on #1952).
    for(int w=i;w<=j;++w){if(taken){before=last;last=plain.at(line.at(w));}else note(plain.at(line.at(w)));}
    i=j+1;
   }
   if(found)previous=k;
  }}
 // Recovery codes.
 {static const QRegularExpression heading(QStringLiteral("(?:recovery|backup|emergency|one-time|single-use)\\s+(?:codes?|keys?)|codes?\\s+de\\s+(?:r[ée]cup[ée]ration|secours)|wiederherstellungscodes?|backup-codes?"),QRegularExpression::CaseInsensitiveOption);
  static const QRegularExpression grouped(QStringLiteral("^[A-Za-z0-9]{3,8}(?:-[A-Za-z0-9]{3,8}){1,3}[,;]?$")),digitsOnly(QStringLiteral("^\\d{4,10}[,;]?$")),mixed(QStringLiteral("^[A-Za-z0-9]{8,20}[,;]?$")),marker(QStringLiteral("^(?:\\d{1,2}[.)]|[•·*\\-–|])$"));
  // Under its heading a grouped code needs no digit (MTAX-CKAP); a run of letters and digits needs both.
  // Recognition misreads a character of a code now and then ("6p4w2-g8q/v" for g8q7v on m74 and k72): one
  // slash, bar or "!" inside a grouped code reads as a letter or digit.
  const auto code=[&](QString t){
   if(std::count_if(t.cbegin(),t.cend(),[](QChar c){return c=='/'||c=='|'||c=='!';})==1&&t.contains('-')){static const QRegularExpression misread(QStringLiteral("(?<=[A-Za-z0-9])[/|!](?=[A-Za-z0-9-])|(?<=-)[/|!](?=[A-Za-z0-9])"));t.replace(misread,QStringLiteral("x"));}
   return grouped.match(t).hasMatch()||digitsOnly.match(t).hasMatch()||(mixed.match(t).hasMatch()&&hasDigit(t)&&std::any_of(t.cbegin(),t.cend(),[](QChar c){return c.isLetter();}));};
  static const QRegularExpression longKey(QStringLiteral("^[A-Za-z0-9]{4,8}(?:-[A-Za-z0-9]{4,8}){4,9}$"));
  // Letters in capitals or beside a digit, not a word with dashes ("two-factor", "read-only-access").
  const auto coded=[&](const QString& t){return hasDigit(t)||(t==t.toUpper()&&std::any_of(t.cbegin(),t.cend(),[](QChar c){return c.isLetter();}));};
  const auto isLongKey=[&](const QString& t){return coded(t)&&longKey.match(t).hasMatch();};
  // Whether rows of codes are a list by themselves: at least three codes, most of them with groups of the same lengths,
  // and either letters and digits mixed or capitals only in the groups (not "well-known"), or digits only as sites print
  // them: six or more in a code, or two groups of four in every row of four rows or more (but no list of years).
  const auto alike=[&](const QList<QList<int>>& rows){
   if(rows.isEmpty())return false;
   static const QRegularExpression year(QStringLiteral("^(?:19|20)\\d\\d$"));
   if(std::all_of(rows.cbegin(),rows.cend(),[&](const QList<int>& row){return year.match(plain.at(row.first())).hasMatch();}))return false;
   QMap<QString,int> shapes;int count=0,likely=0;bool pairs=rows.size()>=4;
   for(const auto& row:rows){
    int fours=0;
    for(const int w:row){
     auto t=plain.at(w);while(t.endsWith(',')||t.endsWith(';'))t.chop(1);
     QList<qsizetype> sizes;for(const auto& part:t.split('-'))sizes.append(part.size());
     // Two codes read as one word (57y2-xs97c4jx-bpf3) have the shape of one.
     const bool two=sizes.size()==3&&sizes.at(1)==sizes.at(0)+sizes.at(2);if(two)sizes.removeAt(1);
     QStringList lengths;for(const auto size:std::as_const(sizes))lengths.append(QString::number(size));
     const int codes=two?2:1;count+=codes;shapes[lengths.join('-')]+=codes;
     const bool letters=std::any_of(t.cbegin(),t.cend(),[](QChar c){return c.isLetter();});
     if(letters?coded(t):digits(t)>=6)likely+=codes;
     // A pair of four digits can be read as one word too (77201946).
     if(!letters&&(t.size()==4||t.size()==8)&&digits(t)==t.size())fours+=int(t.size()/4);else pairs=false;
    }
    pairs&=fours%2==0;
   }
   // One or two are enough when nothing else looks like them: a group that mixes letters and digits
   // (e2qz-swey), or a long key (five groups or more).
   if(count<3)return std::all_of(rows.cbegin(),rows.cend(),[&](const QList<int>& row){return std::all_of(row.cbegin(),row.cend(),[&](int w){
    const auto parts=plain.at(w).split('-');return isLongKey(plain.at(w))||(parts.size()>=2&&std::any_of(parts.cbegin(),parts.cend(),[](const QString& part){return hasDigit(part)&&std::any_of(part.cbegin(),part.cend(),[](QChar c){return c.isLetter();});}));});});
   if(pairs)return true;
   return 2*std::max_element(shapes.cbegin(),shapes.cend()).value()>count&&4*likely>=3*count;};
  const auto chunksOf=[&](const QList<int>& row){
   QList<QList<int>> parts;
   for(int i=0;i<row.size();++i){
    if(parts.isEmpty()||gapOf(row.at(i-1),row.at(i))>2.5)parts.append(QList<int>{});
    parts.last().append(row.at(i));
   }
   return parts;
  };
  for(int k=0;k<keys.size();++k){
   QRect title;int left=0,lineHeight=0,startRow=k;double glyph=0;
   QList<int> headChunk;int matchEndInChunk=-1;
   {const auto& row=lines[keys.at(k)];
    // The heading's own words: those of its row within six characters of each other around the match.
    QString text;QList<int> starts;for(const int w:row){starts.append(int(text.size()));text+=plain.at(w)+' ';}
    const auto m=heading.match(text);
    static const QRegularExpression word(QStringLiteral("^(?=.*\\p{L})[\\p{L}\\p{M}\\d'\\x{2019}-]+$"));
    if(m.hasMatch()){
     int head=-1,tail=-1;for(int i=0;i<row.size();++i)if(starts.at(i)<=m.capturedEnd()&&starts.at(i)+plain.at(row.at(i)).size()>=m.capturedStart()){if(head<0)head=i;tail=i;title=title.united(candidates.at(row.at(i)).rect);}
     lineHeight=title.height();glyph=title.width()/12.0;
     // Up to three words, not what stands before a path's separator ("Settings / Security / Recovery codes").
     left=title.left();for(int i=head;i>0&&i>head-3&&gapOf(row.at(i-1),row.at(i))<=2&&word.match(plain.at(row.at(i-1))).hasMatch();--i)left=qMin(left,candidates.at(row.at(i-1)).rect.left());
     int cFrom=head,cTo=tail;
     while(cFrom>0&&gapOf(row.at(cFrom-1),row.at(cFrom))<=2.5)--cFrom;
     while(cTo+1<row.size()&&gapOf(row.at(cTo),row.at(cTo+1))<=2.5)++cTo;
     for(int i=cFrom;i<=cTo;++i)headChunk.append(row.at(i));
     matchEndInChunk=tail-cFrom+1;
     // Codes on the heading's own row after it ("Recovery codes: MTAX-CKAP GHRQ-PLKD"; Sol on #1952).
     // ...up to the first other word ("Recovery codes: MTAX-CKAP Phone: 212 555 0100" stops at "Phone:").
     QList<int> same;for(int i=0;i<row.size();++i){if(starts.at(i)<m.capturedEnd())continue;const auto& t=plain.at(row.at(i));if(t==QLatin1String(":")||t==QLatin1String("-")||marker.match(t).hasMatch())continue;if(!code(t))break;same.append(row.at(i));}
     if(!same.isEmpty())out.append(same);
    }else if(k+1<keys.size()){
     // #3787: a narrow panel wraps its heading across two visual rows ("Backup Recovery" / "Codes").
     const auto nextChunks=chunksOf(lines[keys.at(k+1)]);
     bool wrapped=false;
     for(const auto& a:chunksOf(row)){
      if(wrapped)break;
      QRect aBox;QString aText;QList<int> aStarts;
      for(const int w:a){aBox=aBox.united(candidates.at(w).rect);aStarts.append(int(aText.size()));aText+=plain.at(w)+' ';}
      const double aGlyph=qMax(1.0,glyphOf(a.first()));
      for(const auto& b:nextChunks){
       QRect bBox;QString bText;QList<int> bStarts;
       for(const int w:b){bBox=bBox.united(candidates.at(w).rect);bStarts.append(int(bText.size()));bText+=plain.at(w)+' ';}
       const int rowH=qMax(aBox.height(),bBox.height());
       if(bBox.top()<=aBox.top()||bBox.top()-aBox.bottom()>2.5*rowH)continue;
       if(bBox.left()<aBox.left()-3*aGlyph||bBox.left()>aBox.right()+3*aGlyph)continue;
       const auto wm=heading.match(aText+bText);
       if(!wm.hasMatch()||wm.capturedStart()>=aText.size()||wm.capturedEnd()<=aText.size())continue;
       int headA=-1;QRect aMatch,bMatch;int tailB=-1;
       for(int i=0;i<a.size();++i)if(aStarts.at(i)<wm.capturedEnd()&&aStarts.at(i)+plain.at(a.at(i)).size()>wm.capturedStart()){if(headA<0)headA=i;aMatch=aMatch.united(candidates.at(a.at(i)).rect);}
       const int off=int(aText.size());
       for(int i=0;i<b.size();++i)if(off+bStarts.at(i)<wm.capturedEnd()&&off+bStarts.at(i)+plain.at(b.at(i)).size()>wm.capturedStart()){tailB=i;bMatch=bMatch.united(candidates.at(b.at(i)).rect);}
       if(headA<0||tailB<0)continue;
       title=aMatch.united(bMatch);
       lineHeight=qMax(aMatch.height(),bMatch.height());
       glyph=qMax(title.width()/12.0,glyphOf(a.at(headA)));
       left=qMin(aMatch.left(),bMatch.left());
       for(int i=headA;i>0&&i>headA-3&&gapOf(a.at(i-1),a.at(i))<=2&&word.match(plain.at(a.at(i-1))).hasMatch();--i)left=qMin(left,candidates.at(a.at(i-1)).rect.left());
       startRow=k+1;headChunk=b;matchEndInChunk=tailB+1;
       QList<int> same;for(int i=tailB+1;i<b.size();++i){const auto& t=plain.at(b.at(i));if(t==QLatin1String(":")||t==QLatin1String("-")||marker.match(t).hasMatch())continue;if(!code(t))break;same.append(b.at(i));}
       if(!same.isEmpty())out.append(same);
       wrapped=true;break;
      }
     }
     if(!wrapped)continue;
    }else continue;}
   // #2987: most sites explain the codes between the heading and the codes ("Each code works once. Keep them in a safe
   // place."). Up to six rows of sentences are passed over, within twelve heights of the heading. What follows them
   // has to look like a list of codes by itself (alike()), since ordinary numbers can stand there as well.
   // A sentence's row ends in a mark, has three words or more with two after the first in lowercase or with a digit, or goes
   // on from the row above, in lowercase or to its full stop ("SMS."). A button or a table's head is none ("Enable",
   // "Part Number", "Order number   Date   Total"): what a wide gap parts is read by itself.
   bool open=false; // the last sentence goes on in the next row
   // A code of small letters alone has no word's place in it (abcd-efgh).
   static const QRegularExpression smallCode(QStringLiteral("^([a-z]{4}-[a-z]{4}|[a-z]{5}-[a-z]{5}|[a-z]{6}-[a-z]{6})(?:-[a-z]{4,6})*$"));
   static const QRegularExpression end(QStringLiteral("[A-Za-z\\x{00c0}-\\x{024f}0-9)][.!?:][)\"'\\x{201d}]?$"));
   static const QSet<QString> polite{"Sie","Ihr","Ihre","Ihren","Ihrer","I"};
   const auto small=[&](int w){const auto& t=plain.at(w);return !smallCode.match(t).hasMatch()&&(t.front().isDigit()||(t.front().isLetter()&&!t.front().isUpper())||polite.contains(t));};
   // #3787: when the matched row itself is an unfinished sentence ("recovery codes in a safe" / "place:"),
   // the next row's one-word ending continues it and the column starts at the sentence's own left edge.
   if(!headChunk.isEmpty()&&!end.match(plain.at(headChunk.last())).hasMatch()){
    const auto size=headChunk.size(),count=qsizetype(std::count_if(headChunk.cbegin()+1,headChunk.cend(),small));
    const bool trailing=matchEndInChunk>0&&matchEndInChunk<size;
    if(size>=3&&count>=2&&(trailing||(size>=4&&count>=3))){
     open=true;
     left=qMin(left,candidates.at(headChunk.first()).rect.left());
    }
   }
   // The rows below in the heading's column: from its left edge to a page's width right of it, so a window
   // beside it neither adds codes nor ends them.
   const auto inColumn=[&](int w){const auto& r=candidates.at(w).rect;return r.left()>=left-3*glyph&&r.left()<=title.left()+qMax(60*glyph,3.0*title.width());};
   const auto sentence=[&](const QList<int>& row){
    for(qsizetype from=0,to=0;from<row.size();from=to){
     to=from+1;while(to<row.size()&&gapOf(row.at(to-1),row.at(to))<=2.5)++to;
     const auto size=to-from,count=qsizetype(std::count_if(row.cbegin()+from+1,row.cbegin()+to,small));
     const auto& last=plain.at(row.at(to-1));const bool ends=end.match(last).hasMatch();
     if((from==0&&open&&!marker.match(plain.at(row.first())).hasMatch()&&(small(row.first())||(ends&&!last.contains(':'))))||(size>=3&&count>=2)||(size>=2&&ends)){open=!ends;return true;}
    }
    return false;};
   int rowsAbove=0,passed=0;QList<QList<int>> found;
   for(int b=startRow+1;b<keys.size()&&b<=startRow+24;++b){
    QList<int> codes;int other=0;bool any=false;QList<int> row;QRect box;
    for(const int w:lines[keys.at(b)]){if(!inColumn(w))continue;any=true;const auto& t=plain.at(w);row.append(w);box=box.united(candidates.at(w).rect);if(code(t)||isLongKey(t))codes.append(w);else if(!marker.match(t).hasMatch())++other;}
    if(!any||(codes.isEmpty()&&other==0)){if(++rowsAbove>3)break;continue;}
    const bool words=codes.isEmpty()||other>int(codes.size());
    // "two-factor authentication." has the shape of a code and a word, but goes on with a sentence.
    if(words||(other>0&&std::none_of(codes.cbegin(),codes.cend(),[&](int w){return coded(plain.at(w));}))){
     if(found.isEmpty()&&sentence(row)){if(++passed>6)break;rowsAbove=0;continue;}
     // Any other such row after a sentence is a heading ("Two-step verification"), but "abcd-efgh Unused" is a code.
     if(words||(passed>0&&found.isEmpty()&&!std::all_of(codes.cbegin(),codes.cend(),[&](int w){return smallCode.match(plain.at(w)).hasMatch();})))break;}
    if(passed>0&&found.isEmpty()&&box.top()-title.bottom()>12*lineHeight)break;
    rowsAbove=0;found.append(codes);
   }
   if(passed==0||alike(found))out.append(found);
  }}
 // Numbered seed phrases.
 {static const QRegularExpression number(QStringLiteral("^(\\d{1,2})[.):,]?$")),word(QStringLiteral("^[a-z]{3,8}$")),glued(QStringLiteral("^(\\d{1,2})[.):]([a-z]{3,8})$"));
  static const QRegularExpression heading(QStringLiteral("(?:recovery|seed|secret|backup|wallet|mnemonic)\\s+(?:recovery\\s+)?(?:phrase|words)|write (?:them |it )?down|\\bmnemonic\\b|\\b(?:12|15|18|21|24)[- ]word|\\bseed\\b"),QRegularExpression::CaseInsensitiveOption);
  struct Pair {int number;QList<int> words;int row=0;};
  QList<Pair> block;int blockStart=-1,lastPairs=-1;bool grid=false;
  const auto close=[&](int end){
   Q_UNUSED(end);
   if(block.isEmpty())return;
   // A numbered list of short words is a seed phrase only under a label that says so (Sr Manager on #1941):
   // shopping, ingredient and spelling lists look the same. Each phrase label from six rows above the block to
   // its last row takes the pairs below it in its own column: from its words' left edge to where its row goes
   // on in another window, so a list in a window beside a wallet's stays visible, and a list that starts
   // higher than the wallet's does not hide the wallet's label (Sol on #1952).
   QSet<int> covered;
   for(int a=qMax(0,blockStart-6);a<=lastPairs;++a){
    const auto& row=lines[keys.at(a)];QString text;QList<int> starts;for(const int w:row){starts.append(int(text.size()));text+=plain.at(w)+' ';}
    const auto m=heading.match(text);if(!m.hasMatch())continue;
    int first=-1,last=-1;
    for(int i=0;i<row.size();++i)if(starts.at(i)<m.capturedEnd()&&starts.at(i)+plain.at(row.at(i)).size()>m.capturedStart()){if(first<0)first=i;last=i;}
    if(first<0)continue;
    while(first>0&&gapOf(row.at(first-1),row.at(first))<=6)--first;
    const int left=candidates.at(row.at(first)).rect.left()-int(3*glyphOf(row.at(first)));int right=INT_MAX;
    // A list's two-digit numbers ("10.") start left of its heading (m74 and k72: a shopping list's 10 to 12
    // beside a wallet's phrase). Only a two-digit number in that margin is the other list's, when that list's one-digit numbers start
    // at its heading within two characters of it; any other pair there stays the phrase's (Sol on #1952).
    int edge=INT_MAX,margin=0;
    for(int i=last+1;i<row.size();++i)if(gapOf(row.at(i-1),row.at(i))>6){edge=candidates.at(row.at(i)).rect.left();margin=int(2*glyphOf(row.at(i)));right=edge;break;}
    const auto neighbours=[&](const Pair& p,int x){
     if(p.number<10||x<edge-margin||x>=edge)return false;
     for(const auto& q:std::as_const(block)){const int qx=candidates.at(q.words.first()).rect.left();if(q.number<10&&qx>=edge&&qx-x<=margin)return true;}
     return false;};
    // One pair a number, the one nearest the label's column when a window beside the list numbers its own (a "0."
    // or a list of its own on the right, with nothing beside the label to bound its column; CodeRabbit on #1952).
    // A number past 24 belongs to no phrase: it is another window's, and would leave the phrase no size.
    QHash<int,Pair> byNumber;const int anchorX=left+int(3*glyphOf(row.at(first)));
    for(const auto& p:std::as_const(block)){
     const int x=candidates.at(p.words.first()).rect.left();
     if(p.row<=a||p.row>a+30||x<left||x>=right||p.number==0||p.number>24||neighbours(p,x))continue;
     const auto it=byNumber.constFind(p.number);
     if(it==byNumber.cend()||std::abs(x-anchorX)<std::abs(candidates.at(it->words.first()).rect.left()-anchorX))byNumber.insert(p.number,p);
    }
    QList<Pair> under=byNumber.values();
    if(under.isEmpty())continue;
    QSet<int> numbers;int top=0;bool several=false;QHash<int,int> perRow;int marked=0;
    for(const auto& p:std::as_const(under)){numbers.insert(p.number);top=qMax(top,p.number);several=several||++perRow[p.row]>=2;const auto& head=plain.at(p.words.first());if(head.contains('.')||head.contains(')')||head.contains(':'))++marked;}
    int size=0;for(const int n:{12,15,18,21,24})if(size==0&&n>=top)size=n;
    // Its numbers are written as a list's ("1." or "1)") or sit several to a row: an editor's line numbers
    // before package names ("1 chalk", "2 chalk") are neither.
    const bool listed=marked*2>=int(under.size())||several;
    if(size>0&&!numbers.contains(0)&&int(numbers.size())>=8&&listed)for(const auto& p:std::as_const(under))if(!covered.contains(p.words.first())){for(const int w:p.words)covered.insert(w);out.append(p.words);}
   }
   block.clear();blockStart=-1;grid=false;
  };
  for(int k=0;k<keys.size();++k){
   const auto& line=lines[keys.at(k)];QList<Pair> pairs;
   for(int i=0;i<line.size();++i){
    const auto& t=plain.at(line.at(i));
    if(const auto g=glued.match(t);g.hasMatch()){pairs.append(Pair{g.captured(1).toInt(),QList<int>{line.at(i)},k});continue;}
    const auto m=number.match(t);
    if(m.hasMatch()&&i+1<line.size()&&word.match(plain.at(line.at(i+1))).hasMatch()&&gapOf(line.at(i),line.at(i+1))<=3){pairs.append(Pair{m.captured(1).toInt(),QList<int>{line.at(i),line.at(i+1)},k});++i;}
   }
   // A row with no numbered word (a window beside the list) does not end it; a blank band of four rows does.
   if(pairs.isEmpty()){if(!block.isEmpty()&&k-lastPairs>4)close(k);continue;}
   if(!block.isEmpty()){const auto above=boxOf(lastPairs),under=boxOf(k);if(under.top()-above.bottom()>4*qMax(above.height(),under.height()))close(k);}
   if(block.isEmpty())blockStart=k;
   block+=pairs;lastPairs=k;grid=grid||pairs.size()>=2;
  }
  close(int(keys.size()));}
 return out;
}
// #3776: webhook URLs (Slack, Discord, Teams, Zapier, Google Chat, Azure Logic) wrapped across
// two or more lines in a narrow browser card, console panel, or word-wrapped editor.
bool webhookMatched(const QString& text) {
 static const QString closers=QStringLiteral("\"'`)]};,\u201D\u2019\u00BB");
 for(const auto& pattern:webhookPatterns()){
  const auto m=pattern.match(text);
  if(!m.hasMatch())continue;
  auto url=text.mid(m.capturedStart());
  qsizetype end=url.size();while(end>0&&closers.contains(url.at(end-1)))--end;
  url.truncate(end);
  if(webhookCredentialsMasked(url))continue;
  return true;
 }
 return false;
}
QList<QList<int>> wrappedWebhookMatches(const QList<int>& keys,int k,const QMap<int,QList<int>>& lines,const QList<QString>& plain,const QList<RecognizedWord>& candidates,const QSet<int>& shown,bool hasConfidence) {
 QList<QList<int>> out;
 const auto& line=lines[keys.at(k)];
 const auto looseSegs=segments(line,plain,candidates,true);
 if(looseSegs.isEmpty())return out;
 static const QRegularExpression webhookStart(QStringLiteral("(?i)(?:hooks[.,]?s[a-z1|]{1,3}ck[.,]?com/|discord(?:app)?[.,]?com/|webhook[.,]?office[.,]?com/|hooks[.,]?zapier[.,]?com/|chat[.,]?googleapis[.,]?com/|logic[.,]?azure[.,]?com)"));
 static const QString terminators=QStringLiteral("\"'`)]};,\u201D\u2019\u00BB");
 const auto glyphOf=[&](int w){return double(candidates.at(w).rect.width())/qMax<qsizetype>(1,plain.at(w).size());};
 const auto chunksOf=[&](const QList<int>& row){
  QList<QList<int>> parts;
  for(int i=0;i<row.size();++i){
   const auto& a=candidates.at(row.at(qMax(0,i-1))).rect;const auto& b=candidates.at(row.at(i)).rect;
   const double g=qMax(glyphOf(row.at(qMax(0,i-1))),glyphOf(row.at(i)));
   if(parts.isEmpty()||b.left()-a.right()>6*qMax(1.0,g))parts.append(QList<int>{});
   parts.last().append(row.at(i));
  }
  return parts;
 };
 const auto boxOf=[&](const QList<int>& ws){
  QRect r;int chars=0,inked=0;
  for(const int w:ws){r=r.united(candidates.at(w).rect);chars+=int(plain.at(w).size());inked+=candidates.at(w).rect.width();}
  return std::pair{r,double(inked)/qMax(1,chars)};
 };
 const auto gluedEnd=[&](const QList<int>& ws,int from){
  int end=from;
  int reached=candidates.at(ws.at(from)).rect.right();
  while(end+1<ws.size()){
   const int cur=ws.at(end),nxt=ws.at(end+1);
   const auto& b=candidates.at(nxt).rect;
   const double g=qMax(1.0,qMax(glyphOf(cur),glyphOf(nxt)));
   const double dist=b.left()-reached;
   if(dist>1.25*g)break;
   if(dist>0.6*g){
    const auto& l=plain.at(cur);const auto& r=plain.at(nxt);
    const bool urlJoin=(!l.isEmpty()&&QStringLiteral("./:_-").contains(l.back()))||(!r.isEmpty()&&QStringLiteral("./?&").contains(r.front()))||r.contains('/')||r.contains('=');
    const auto shape=wordShape(r);
    if(!urlJoin&&!(shape.odd>shape.ordinary&&!shape.spoken))break;
   }
   reached=qMax(reached,b.right());++end;
  }
  return end;
 };
 const auto rowChunks=chunksOf(line);
 static const QRegularExpression assignStmt(QStringLiteral("^[A-Za-z_][A-Za-z0-9_.-]*[=:](?![=:\"'`)\\]};,\u201D\u2019]*$)"));
 static const QRegularExpression otherStmt(QStringLiteral("^(?:[+-](?:[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+|[A-Z]{3,}|[a-z][a-z0-9]*(?:_[a-z0-9]+)+)[=:][^=\\s\"'`\u201C\u201D\u2018\u2019]|[$#%>]|[\\w.-]+@[\\w.-]+:\\S*[$#%]|https?://)"),QRegularExpression::CaseInsensitiveOption);
 static const QRegularExpression lineNum(QStringLiteral("^\\d{1,5}$"));
 static const QRegularExpression urlChars(QStringLiteral("^[A-Za-z0-9_@%&=/?.,+-]+$"));
 for(const auto& seg:looseSegs){
  qsizetype startAt=-1;
  for(auto it=webhookStart.globalMatch(seg.text);it.hasNext();)startAt=it.next().capturedStart();
  if(startAt<0)continue;
  const int startPiece=pieceAt(seg,startAt);
  const int endPiece=gluedEnd(seg.words,startPiece);
  const int lastWord=seg.words.at(endPiece);
  if(plain.at(lastWord).isEmpty()||terminators.contains(plain.at(lastWord).back()))continue;
  const QList<int>* home=nullptr;
  for(const auto& ch:rowChunks)if(ch.contains(lastWord)){home=&ch;break;}
  if(!home||home->last()!=lastWord)continue;
  QString combined;QList<int> acc;
  for(int p=startPiece;p<=endPiece;++p){acc.append(seg.words.at(p));combined+=plain.at(seg.words.at(p));}
  // Open quote on the webhook's first line (for short letter-only tails closing it, e.g. Kate .env).
  QString closing;
  {QString chunkText;for(const int w:*home)chunkText+=plain.at(w);
   const auto odd=[&](const QString& fam){qsizetype n=0;for(const auto c:std::as_const(chunkText))if(fam.contains(c))++n;return n%2==1;};
   for(const auto& fam:{QStringLiteral("\"\u201C\u201D"),QStringLiteral("'\u2018\u2019\u2032"),QStringLiteral("`")})if(odd(fam)){closing=fam;break;}}
  auto [prevBox,charW]=boxOf(*home);
  const int chunkLeft=prevBox.left();
  const int segLeft=candidates.at(seg.words.at(startPiece)).rect.left();
  const int minLeft=qMin(chunkLeft,segLeft),maxLeft=qMax(chunkLeft,segLeft);
  const bool lineNumbered=home->size()>1&&lineNum.match(plain.at(home->first())).hasMatch();
  QList<int> best;int addedLines=0;
  for(int follow=k+1;follow<keys.size()&&addedLines<8;++follow){
   const auto& nextLine=lines[keys.at(follow)];
   const auto nextBox=boxOf(nextLine).first;
   if(nextBox.top()<=prevBox.top())continue;
   if(nextBox.top()-prevBox.top()>3*qMax(prevBox.height(),nextBox.height()))break;
   const auto nextChunks=chunksOf(nextLine);
   const QList<int>* matchChunk=nullptr;int bestDist=INT_MAX;
   for(const auto& ch:nextChunks){
    const int left=candidates.at(ch.first()).rect.left();
    if(left<minLeft-4.5*charW||left>maxLeft+4.5*charW)continue;
    const int dist=std::abs(left-segLeft);
    if(dist<bestDist){bestDist=dist;matchChunk=&ch;}
   }
   if(!matchChunk)continue;
   const auto& u=*matchChunk;
   const auto [uBox,uChar]=boxOf(u);
   if(uBox.top()<=prevBox.top()||uBox.top()-prevBox.top()>3*qMax(prevBox.height(),uBox.height()))break;
   if(lineNumbered&&u.size()>1&&lineNum.match(plain.at(u.first())).hasMatch())break;
   const bool inQuery=combined.endsWith('?')||combined.endsWith('&');
   if(otherStmt.match(plain.at(u.first())).hasMatch()||(!inQuery&&assignStmt.match(plain.at(u.first())).hasMatch())||digestLine(u,plain))break;
   if(u.size()>=2&&(plain.at(u.at(1))==QLatin1String("=")||plain.at(u.at(1))==QLatin1String(":")))break;
   const int runEnd=gluedEnd(u,0);
   QList<int> runWords;QString cont;bool hasShown=false;
   for(int p=0;p<=runEnd;++p){const int w=u.at(p);if(shown.contains(w))hasShown=true;runWords.append(w);cont+=plain.at(w);}
   if(hasShown||cont.isEmpty()||combined.size()+cont.size()>320)break;
   qsizetype coreEnd=cont.size();while(coreEnd>0&&terminators.contains(cont.at(coreEnd-1)))--coreEnd;
   const QString core=cont.left(coreEnd);
   const bool closedByPunct=core.size()<cont.size();
   const bool closesQuote=!closing.isEmpty()&&closedByPunct&&std::any_of(cont.cbegin()+core.size(),cont.cend(),[&](QChar c){return closing.contains(c);});
   if(core.isEmpty()||!urlChars.match(core).hasMatch())break;
   // Don't swallow a separate prefixed token on the next line.
   {const auto uSegs=segments(runWords,plain,candidates,false,&shown);
    if(!uSegs.isEmpty()){
     QList<Found> own;segmentMatches(uSegs.first(),0,int(uSegs.first().words.size())-1,own,&candidates,hasConfidence);
     if(std::any_of(own.cbegin(),own.cend(),[](const Found& f){return f.length>0;}))break;
    }}
   // A pure token/secret tail (no path slash or query assignment) must look token-shaped rather than
   // ordinary prose or a card/email row, unless it is a short tail closing the open quote from the
   // webhook line. Path/query continuations skip otherMatch so a 17-19 digit Discord webhook ID or
   // Teams UUID that happens to pass Luhn is not rejected.
   if(!core.contains('/')&&!core.contains('=')&&!core.contains('&')){
    if(otherMatch(runWords,plain,candidates))break;
    const auto shape=wordShape(core);
    const bool shortQuoted=closesQuote&&core.size()<=7;
    if(!(shortQuoted||(shape.odd>shape.ordinary&&!shape.spoken)))break;
   }
   combined+=cont;acc+=runWords;++addedLines;
   if(webhookMatched(combined))best=acc;
   prevBox=uBox;charW=uChar;
   if(closedByPunct||runEnd!=u.size()-1)break;
  }
  if(!best.isEmpty())out.append(best);
 }
 return out;
}
// #2134: each match with the rules that found it (KeyMatch::rules), for false-alarm reports.
// #3779: optional sub-word spans when only part of a recognized word is covered (e.g. a URL
// query password parameter's value).
struct KeyMatch {QList<int> words;QStringList rules;QList<WordSpan> spans={};};
// #3779: password query parameters in web links (single-line, OCR-split, or wrapped across
// lines in the same column), returning sub-word spans over each parameter's value so the rest
// of the link stays readable.
QList<KeyMatch> urlPasswordMatches(const QList<int>& keys,const QMap<int,QList<int>>& lines,const QList<QString>& plain,const QList<RecognizedWord>& candidates) {
 QList<KeyMatch> out;
 static const QRegularExpression webStart(QStringLiteral("(?i)(?:https?:/{1,2}|(?<![A-Za-z0-9_.@/-])[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?(?:\\.[A-Za-z0-9-]+)*\\.[A-Za-z]{2,15}/)"));
 static const QRegularExpression schemeWord(QStringLiteral("(?i)^[\"'`(<\\[\u201C\u2018]?https?:$"));
 static const QRegularExpression meetingUrl(QStringLiteral("(?i)(?:teams\\.(?:microsoft|live)\\.com/meet/|/meet/[A-Za-z0-9_-]{6,})"));
 static const QRegularExpression otherStmt(QStringLiteral("^(?:[+-](?:[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+|[A-Z]{3,}|[a-z][a-z0-9]*(?:_[a-z0-9]+)+)[=:][^=\\s\"'`\u201C\u201D\u2018\u2019]|[$#%>]|[\\w.-]+@[\\w.-]+:\\S*[$#%]|https?://)"),QRegularExpression::CaseInsensitiveOption);
 static const QRegularExpression lineNum(QStringLiteral("^\\d{1,5}$"));
 static const QRegularExpression urlChars(QStringLiteral("^[A-Za-z0-9_@%&=/?.,+~#-]+$"));
 static const QRegularExpression isoDate(QStringLiteral("^(?:19|20)\\d\\d[-./]\\d{1,2}[-./]\\d{1,2}$")),
  yearOnly(QStringLiteral("^(?:19|20)\\d\\d$")),
  titleOrLowerWord(QStringLiteral("^(?:[A-Z][a-z]{2,}|[a-z]{4,})$"));
 static const QString terminators=QStringLiteral("\"'`)]};,>\u201D\u2019\u00BB");
 const auto glyphOf=[&](int w){return double(candidates.at(w).rect.width())/qMax<qsizetype>(1,plain.at(w).size());};
 const auto chunksOf=[&](const QList<int>& row){
  QList<QList<int>> parts;
  for(int i=0;i<row.size();++i){
   const auto& a=candidates.at(row.at(qMax(0,i-1))).rect;const auto& b=candidates.at(row.at(i)).rect;
   const double g=qMax(glyphOf(row.at(qMax(0,i-1))),glyphOf(row.at(i)));
   if(parts.isEmpty()||b.left()-a.right()>6*qMax(1.0,g))parts.append(QList<int>{});
   parts.last().append(row.at(i));
  }
  return parts;
 };
 const auto boxOf=[&](const QList<int>& ws){
  QRect r;int chars=0,inked=0;
  for(const int w:ws){r=r.united(candidates.at(w).rect);chars+=int(plain.at(w).size());inked+=candidates.at(w).rect.width();}
  return std::pair{r,double(inked)/qMax(1,chars)};
 };
 const auto gluedEnd=[&](const QList<int>& ws,int from){
  int end=from;
  int reached=candidates.at(ws.at(from)).rect.right();
  while(end+1<ws.size()){
   const int cur=ws.at(end),nxt=ws.at(end+1);
   const auto& l=plain.at(cur);const auto& r=plain.at(nxt);
   const auto& b=candidates.at(nxt).rect;
   const double g=qMax(1.0,qMax(glyphOf(cur),glyphOf(nxt)));
   const double dist=b.left()-reached;
   const bool queryBoundary=(!l.isEmpty()&&QStringLiteral("?&=").contains(l.back()))||(!r.isEmpty()&&QStringLiteral("?&=").contains(r.front()));
   const bool schemeSplit=schemeWord.match(l).hasMatch()&&r.startsWith(QLatin1String("//"));
   if(dist>(queryBoundary||schemeSplit?1.5:1.25)*g)break;
   if(dist>0.6*g&&!queryBoundary&&!schemeSplit){
    const bool urlJoin=(!l.isEmpty()&&QStringLiteral("./:_-").contains(l.back()))||(!r.isEmpty()&&QStringLiteral("./").contains(r.front()))||r.contains('/')||r.contains('=');
    const auto shape=wordShape(r);
    if(!urlJoin&&!(shape.odd>shape.ordinary&&!shape.spoken))break;
   }
   reached=qMax(reached,b.right());++end;
  }
  return end;
 };
 struct Piece {int word=0;int start=0;int length=0;};
 // Scan one assembled URL string (from `urlAt` to `urlEnd`) for password query parameters and
 // emit a KeyMatch per password parameter with exact WordSpans over its value.
 QSet<int> handled;
 const auto scanUrl=[&](const QString& text,const QList<Piece>& pieces,int urlAt,int urlEnd,bool allowQueryStart){
  qsizetype qPos=text.indexOf('?',urlAt);
  if((qPos<0||qPos>=urlEnd)&&!allowQueryStart){
   // OCR on underlined links occasionally reads "?" as "7" right before pwd=/passcode=/password=.
   static const QRegularExpression qSeven(QStringLiteral("/[A-Za-z0-9_-]{2,}(7)(?=(?:pwd|passcode|password)=)"),QRegularExpression::CaseInsensitiveOption);
   const auto m7=qSeven.match(text,urlAt);
   if(m7.hasMatch()&&m7.capturedStart(1)<urlEnd)qPos=m7.capturedStart(1);
  }
  const qsizetype startQuery=qPos>=0&&qPos<urlEnd?qPos+1:(allowQueryStart?urlAt:-1);
  if(startQuery<0||startQuery>=urlEnd)return;
  const QString beforeQuery=qPos>=0?text.mid(urlAt,qPos-urlAt):QString();
  const bool isMeeting=!beforeQuery.isEmpty()&&meetingUrl.match(beforeQuery).hasMatch();
  qsizetype pos=startQuery;
  while(pos<urlEnd){
   qsizetype amp=text.indexOf('&',pos);
   if(amp<0||amp>urlEnd)amp=urlEnd;
   qsizetype hash=text.indexOf('#',pos);
   if(hash>=0&&hash<amp){amp=hash;urlEnd=hash;}
   const qsizetype eq=text.indexOf('=',pos);
   if(eq>pos&&eq<amp){
    QString name=text.mid(pos,eq-pos);
    // Tesseract can double "?" as "?2" or "??" before a parameter name ("?2password=...").
    if(name.size()>3&&(name.front()=='?'||name.front()=='2'||name.front()=='7')){
     static const QSet<QString> exactCore{"pwd","passcode","password","passwd"};
     if(exactCore.contains(name.mid(1).toLower()))name.remove(0,1);
    }
    qsizetype vStart=eq+1,vEnd=amp;
    while(vEnd>vStart&&terminators.contains(text.at(vEnd-1)))--vEnd;
    if(vEnd>vStart&&text.at(vEnd-1)=='.'&&vEnd==urlEnd)--vEnd;
    const QString value=text.mid(vStart,vEnd-vStart);
    static const QRegularExpression validName(QStringLiteral("^[A-Za-z_][A-Za-z0-9_.-]{0,63}$"));
    if(validName.match(name).hasMatch()&&urlPasswordParam(name,isMeeting)&&urlPasswordValue(value,name,isMeeting)){
     QList<int> matchWords;QList<WordSpan> spans;
     for(const auto& pc:pieces){
      const int pStart=pc.start,pEnd=pc.start+pc.length;
      const int ovStart=qMax(int(vStart),pStart),ovEnd=qMin(int(vEnd),pEnd);
      if(ovStart>=ovEnd)continue;
      if(!matchWords.contains(pc.word))matchWords.append(pc.word);
      const int localFrom=ovStart-pStart,localTo=ovEnd-pStart;
      const int candLen=int(candidates.at(pc.word).text.size());
      // Only emit a sub-word span when NFKC kept the word's length and the value covers strictly
      // part of the word; otherwise cover the word whole.
      if(candLen==pc.length&&(localFrom>0||localTo<candLen))spans.append({pc.word,localFrom,localTo});
     }
     if(!matchWords.isEmpty()){
      for(const int w:matchWords)handled.insert(w);
      out.append({matchWords,{QStringLiteral("structural")},spans});
     }
    }
   }
   pos=amp+1;
  }
 };
 QSet<int> urlStarts;
 for(int k=0;k<keys.size();++k){
  const auto& line=lines[keys.at(k)];
  const auto rowChunks=chunksOf(line);
  for(const auto& home:rowChunks){
   for(int idx=0;idx<home.size();++idx){
    const int firstWord=home.at(idx);
    if(urlStarts.contains(firstWord))continue;
    const int startIdx=idx;
    const int runEnd=gluedEnd(home,idx);
    idx=runEnd;
    QString combined;QList<Piece> pieces;
    for(int p=startIdx;p<=runEnd;++p){const int w=home.at(p);pieces.append({w,int(combined.size()),int(plain.at(w).size())});combined+=plain.at(w);}
    if(!combined.contains('/'))continue;
    const auto wm=webStart.match(combined);
    if(!wm.hasMatch())continue;
    // Skip email addresses mistakenly looking like host.tld/ (e.g. mail@host.tld/x).
    const int urlAt=int(wm.capturedStart());
    if(urlAt>0&&combined.at(urlAt-1)=='@')continue;
    for(const auto& pc:pieces)urlStarts.insert(pc.word);
    // Find where the URL itself ends if closed by punctuation inside this first line's run.
    int urlEnd=int(combined.size());
    for(int i=urlAt;i<int(combined.size());++i){
     if(terminators.contains(combined.at(i))){urlEnd=i;break;}
    }
    const bool closedOnLine=urlEnd<int(combined.size());
    if(!closedOnLine&&runEnd==home.size()-1){
     // Open quote on the URL's first line (for quoted URLs wrapped across lines).
     QString closing;
     {QString chunkText;for(const int w:home)chunkText+=plain.at(w);
      const auto odd=[&](const QString& fam){qsizetype n=0;for(const auto c:std::as_const(chunkText))if(fam.contains(c))++n;return n%2==1;};
      for(const auto& fam:{QStringLiteral("\"\u201C\u201D"),QStringLiteral("'\u2018\u2019\u2032"),QStringLiteral("`")})if(odd(fam)){closing=fam;break;}}
     auto [prevBox,charW]=boxOf(home);
     const int chunkLeft=prevBox.left();
     const int segLeft=candidates.at(firstWord).rect.left();
     const int minLeft=qMin(chunkLeft,segLeft),maxLeft=qMax(chunkLeft,segLeft);
     const bool lineNumbered=home.size()>1&&lineNum.match(plain.at(home.first())).hasMatch();
     int addedLines=0;
     for(int follow=k+1;follow<keys.size()&&addedLines<4;++follow){
      const auto& nextLine=lines[keys.at(follow)];
      const auto nextBox=boxOf(nextLine).first;
      if(nextBox.top()<=prevBox.top())continue;
      if(nextBox.top()-prevBox.top()>3*qMax(prevBox.height(),nextBox.height()))break;
      const auto nextChunks=chunksOf(nextLine);
      const QList<int>* matchChunk=nullptr;int bestDist=INT_MAX;
      for(const auto& ch:nextChunks){
       const int left=candidates.at(ch.first()).rect.left();
       if(left<minLeft-4.5*charW||left>maxLeft+4.5*charW)continue;
       const int dist=std::abs(left-segLeft);
       if(dist<bestDist){bestDist=dist;matchChunk=&ch;}
      }
      if(!matchChunk)continue;
      const auto& u=*matchChunk;
      const auto [uBox,uChar]=boxOf(u);
      if(uBox.top()<=prevBox.top()||uBox.top()-prevBox.top()>3*qMax(prevBox.height(),uBox.height())||uBox.top()-prevBox.bottom()>1.8*qMax(prevBox.height(),uBox.height()))break;
      if(lineNumbered&&u.size()>1&&lineNum.match(plain.at(u.first())).hasMatch())break;
      const int uRunEnd=gluedEnd(u,0);
      QString cont;QList<Piece> contPieces;QList<int> contWords;
      for(int p=0;p<=uRunEnd;++p){const int w=u.at(p);contWords.append(w);contPieces.append({w,int(combined.size()+cont.size()),int(plain.at(w).size())});cont+=plain.at(w);}
      if(cont.isEmpty()||combined.size()+cont.size()>400)break;
      int coreEnd=int(cont.size());
      for(int i=0;i<int(cont.size());++i)if(terminators.contains(cont.at(i))){coreEnd=i;break;}
      const QString core=cont.left(coreEnd);
      const bool closedHere=coreEnd<int(cont.size());
      const bool closesQuote=!closing.isEmpty()&&closedHere&&std::any_of(cont.cbegin()+coreEnd,cont.cend(),[&](QChar c){return closing.contains(c);});
      if(core.isEmpty()||!urlChars.match(core).hasMatch())break;
      if(otherStmt.match(plain.at(u.first())).hasMatch()||digestLine(u,plain))break;
      if(u.size()>=2&&(plain.at(u.at(1))==QLatin1String("=")||plain.at(u.at(1))==QLatin1String(":")))break;
      if(plain.at(u.first()).endsWith(':'))break;
      // Decide whether `core` genuinely continues the URL from `combined` (never swallowing prose or
      // the next line of an invite such as "Meeting ID:" or "Passcode: 482913").
      const QString urlSoFar=combined.mid(urlAt);
      const qsizetype qAt=urlSoFar.indexOf('?');
      bool accept=false;
      if(urlSoFar.endsWith('?')||urlSoFar.endsWith('&')){
       accept=core.contains('=')||(uRunEnd==u.size()-1&&core.size()<=20&&std::all_of(core.cbegin(),core.cend(),[](QChar c){return c.isLetter()||c=='_'||c=='-';}));
      }else if(urlSoFar.endsWith('=')){
       const bool multiProse=uRunEnd<u.size()-1&&!core.contains('&')&&!closesQuote&&!hasDigit(core)&&wordShape(core).odd<=wordShape(core).ordinary;
       accept=!multiProse&&labelKind({plain.at(u.first())})==Label::None&&!isoDate.match(core).hasMatch();
      }else if(urlSoFar.endsWith('/')){
       accept=core.contains('?')||core.contains('&')||core.contains('/');
      }else if(qAt<0){
       accept=core.startsWith('?')||core.startsWith('/')||(core.contains('?')&&(core.contains('=')||core.endsWith('?')))||(core.contains('/')&&(core.endsWith('?')||core.endsWith('=')));
      }else{
       const qsizetype lastSep=qMax(urlSoFar.lastIndexOf('?'),urlSoFar.lastIndexOf('&'));
       const qsizetype lastEq=urlSoFar.indexOf('=',lastSep+1);
       if(lastEq<0){
        accept=core.contains('=');
       }else if(core.startsWith('&')){
        accept=true;
       }else{
        const qsizetype firstAmp=core.indexOf('&');
        const qsizetype firstEq=core.indexOf('=');
        if(firstAmp>0&&(firstEq<0||firstEq>firstAmp)){
         accept=true;
        }else if(firstEq<0){
         // Mid-value wrap of the current query parameter: only continue when the open parameter is
         // a password parameter and line 2 is a standalone token/code tail.
         const QString curName=urlSoFar.mid(lastSep+1,lastEq-(lastSep+1));
         const QString curVal=urlSoFar.mid(lastEq+1);
         const bool isMeeting=meetingUrl.match(urlSoFar.left(qAt)).hasMatch();
         if(urlPasswordParam(curName,isMeeting)&&(uRunEnd==u.size()-1||closesQuote)&&!otherMatch(contWords,plain,candidates)){
          const bool valAllDigits=std::all_of(curVal.cbegin(),curVal.cend(),[](QChar c){return c.isDigit();});
          const bool tailAllDigits=std::all_of(core.cbegin(),core.cend(),[](QChar c){return c.isDigit();});
          const auto shape=wordShape(core);
          const bool tokenTail=(shape.odd>shape.ordinary&&!shape.spoken)||(closesQuote&&core.size()<=7);
          const bool digitTail=tailAllDigits&&(valAllDigits||curVal.size()<6)&&!yearOnly.match(core).hasMatch();
          accept=(tokenTail||digitTail)&&!isoDate.match(core).hasMatch()&&!titleOrLowerWord.match(core).hasMatch();
         }
        }
       }
      }
      if(!accept)break;
      combined+=cont;pieces+=contPieces;++addedLines;
      for(const int w:contWords)urlStarts.insert(w);
      urlEnd=int(combined.size())-(int(cont.size())-coreEnd);
      prevBox=uBox;charW=uChar;
      if(closedHere||uRunEnd!=u.size()-1)break;
     }
    }
    scanUrl(combined,pieces,urlAt,urlEnd,false);
   }
  }
 }
 // Also catch an orphan query fragment whose host/path scrolled off the top (e.g. "?pwd=R7k2mPq9xWn4"
 // or "84920173645?pwd=R7k2mPq9xWn4").
 static const QRegularExpression orphanQuery(QStringLiteral("[?&]([A-Za-z_][A-Za-z0-9_.-]{0,63})="));
 for(int k=0;k<keys.size();++k){
  const auto& line=lines[keys.at(k)];
  for(const int w:line){
   if(handled.contains(w))continue;
   const auto& text=plain.at(w);
   if(!text.contains('=')||(!text.contains('?')&&!text.contains('&')))continue;
   const auto om=orphanQuery.match(text);
   if(!om.hasMatch())continue;
   const int qAt=int(om.capturedStart());
   int urlEnd=int(text.size());
   for(int i=qAt;i<int(text.size());++i)if(terminators.contains(text.at(i))){urlEnd=i;break;}
   scanUrl(text,{{w,0,int(text.size())}},qAt+1,urlEnd,true);
  }
 }
 return out;
}
QList<KeyMatch> keyMatches(const QList<RecognizedWord>& candidates,const QList<QString>& plain) {
 QMap<int,QList<int>> lines;for(int i=0;i<candidates.size();++i)lines[candidates.at(i).line].append(i);
 const auto lineText=[&](const QList<int>& line){QStringList words;for(const int i:line)words.append(plain.at(i));return words.join(' ');};
 static const QRegularExpression begin(QStringLiteral("[-—–~_=.]{2,} ?BEGIN\\b[A-Z0-9 ]*PRIVATE ?KEY")),end(QStringLiteral("[-—–~_=.]{2,} ?END\\b[A-Z0-9 ]*PRIVATE ?KEY"));
 QList<QList<int>> out;QStringList why;QList<QList<WordSpan>> outSpans;
 const auto add=[&](QList<QList<int>> more,const QString& rule){for(auto& words:more){out.append(std::move(words));why.append(rule);outSpans.emplaceBack();}};
 const bool hasConfidence=std::any_of(candidates.cbegin(),candidates.cend(),[](const RecognizedWord& w){return w.confidence>0;});
 const auto shown=publicWords(lines,plain,candidates);
 const auto keys=lines.keys();
 // #3779: password parameters in web links (single-line and wrapped), with sub-word spans.
 QHash<int,QList<WordSpan>> urlCovered,urlSpansByWord;
 for(auto& um:urlPasswordMatches(keys,lines,plain,candidates)){
  QSet<int> spannedInMatch;
  for(const auto& sp:std::as_const(um.spans)){spannedInMatch.insert(sp.word);urlCovered[sp.word].append(sp);urlSpansByWord[sp.word].append(sp);}
  for(const int w:std::as_const(um.words))if(!spannedInMatch.contains(w))urlCovered[w].append({w,0,int(plain.at(w).size())});
  out.append(std::move(um.words));why.append(um.rules.join(','));outSpans.append(std::move(um.spans));
 }
 // #2825: a key ID read with too few characters ("AKIAAADAA"), known by its width: a word of capitals and digits that starts
 // with AKIA and is twelve times as wide as it is tall or more, which takes more characters than were read. A placeholder is none.
 for(int i=0;i<plain.size();++i){
  static const QRegularExpression head(QStringLiteral("^[=:/\"'(\\[]?AKIA(?![X0O]+$)([A-Z0-9]{4,15})$"));
  const auto& box=candidates.at(i).rect;
  if(!shown.contains(i)&&plain.at(i).size()<=19&&box.height()>0&&box.width()>=12*box.height())
   if(const auto found=head.match(plain.at(i));found.hasMatch()&&!placeholder(found.captured(1))&&!masked(found.captured(1)))add({{i}},QStringLiteral("prefix.0"));
 }
 // #1897: what a line gives the wrap checks is the same whichever token above reaches it, so it is
 // worked out once: its segments, whether its first holds a card or an address, and that segment's
 // own matches. Every line still starts its own chain (Sol on #1902), at the cost of these lookups.
 struct LineFacts {QList<Segment> segments;bool otherDone=false,other=false,ownDone=false;QList<Found> own;bool pem=false,statement=false,numbered=false,digit=false,upper=false,longWord=false;qsizetype lowercase=0;};
 QHash<int,LineFacts> facts;
 // The two costly facts are worked out only when a chain asks for them (Sol on #1902).
 const auto otherOf=[&](LineFacts& f){if(!f.otherDone){f.otherDone=true;f.other=!f.segments.isEmpty()&&otherMatch(f.segments.first().words,plain,candidates);}return f.other;};
 const auto ownOf=[&](LineFacts& f)->const QList<Found>&{if(!f.ownDone){f.ownDone=true;if(!f.segments.isEmpty())segmentMatches(f.segments.first(),0,int(f.segments.first().words.size())-1,f.own,&candidates,hasConfidence);}return f.own;};
 const auto factsOf=[&](int key)->LineFacts&{
  auto it=facts.find(key);
  if(it==facts.end()){
   LineFacts f;f.segments=segments(lines[key],plain,candidates,false,&shown);
   const auto& line=lines[key];
   // A wrapped remainder ends where an inline comment starts ("…Ui5" "=" "#" "development"): the
   // comment's words neither join the cover nor decide whether the line is a remainder (Sol on #1916).
   if(!f.segments.isEmpty()){
    auto& first=f.segments.first();
    for(int i=1;i<first.words.size();++i){
     const auto& t=plain.at(first.words.at(i));
     // A comment marker as a word of its own: "//Q1WEr3…" inside an open quoted value is the value.
     if(t==QLatin1String("#")||t==QLatin1String("//")){first.text.truncate(first.starts.at(i));first.words.resize(i);first.starts.resize(i);first.heads.clear();first.headsFound=false;first.counts={};break;}
    }
   }
   if(!f.segments.isEmpty()){
    const auto& tail=f.segments.first().text;for(const auto c:tail){f.digit=f.digit||c.isDigit();f.upper=f.upper||c.isUpper();}
    static const QRegularExpression prose(QStringLiteral("[a-z]{5,}")),word(QStringLiteral("[a-z]{4,}"));
    for(auto it=prose.globalMatch(tail);it.hasNext();)f.lowercase+=it.next().capturedLength();
    f.longWord=word.match(tail).hasMatch();
   }
   const auto text=lineText(line);f.pem=begin.match(text).hasMatch()||end.match(text).hasMatch();
   // #1894: a line that starts a new statement is no token's remainder: an assignment ("PORT=8080",
   // "host:" after an editor's line number) or a line with a hash word. A wrapped remainder is base64,
   // hex or a JWT's part, with an "=" only as padding at its end. Base64 padding before closing
   // punctuation ("…L=\",") is a remainder's end; an empty snake-case assignment ("DATABASE_URL=") is
   // a new statement. Judged on the line's first recognized word after a line number, not on the
   // words joined (Sol on #1901: "…==”" "// note").
   static const QRegularExpression assignment(QStringLiteral("^[A-Za-z_][A-Za-z0-9_.-]*[=:](?![=:\"'`)\\]};,\u201D\u2019]*$)")),number(QStringLiteral("^\\d{1,5}$"));
   static const QRegularExpression empty(QStringLiteral("^(?:[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+|[a-z][a-z0-9]*(?:_[a-z0-9]+)+)[=:][\"'`\u201C\u201D]*[;,]?$"));
   f.numbered=line.size()>1&&number.match(plain.at(line.first())).hasMatch();
   const int lead=f.numbered||(line.size()>1&&plain.at(line.first()).size()==1&&!plain.at(line.first()).front().isLetterOrNumber())?1:0;
   const auto& firstWord=plain.at(line.at(lead));
   // A name, then "=" or ":" as a word of its own ("DEBUG_MODE" "=" "0", Sol on #1901).
   static const QRegularExpression name(QStringLiteral("^[A-Za-z_][A-Za-z0-9_.-]*$"));
   // ...with a value after it, not an inline comment ("…Ui5" "=" "#" "dev" is padding); an empty
   // snake-case name with its "=" alone ("DATABASE_URL" "=") is a new statement too (#1914).
   const bool operatorWord=lead+1<line.size()&&(plain.at(line.at(lead+1))==QLatin1String("=")||plain.at(line.at(lead+1))==QLatin1String(":"));
   const bool commentAfter=lead+2<line.size()&&(plain.at(line.at(lead+2)).startsWith('#')||plain.at(line.at(lead+2)).startsWith(QLatin1String("//")));
   static const QRegularExpression snake(QStringLiteral("^(?:[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+|[a-z][a-z0-9]*(?:_[a-z0-9]+)+)$"));
   const bool separated=operatorWord&&name.match(firstWord).hasMatch()&&(lead+2<line.size()&&!commentAfter?true:snake.match(firstWord).hasMatch());
   // #1941: also a diff's line of a setting ("+PORT=3000") and a line after a shell or SQL prompt: a lone sign,
   // user@host:path$, or a lowercase program name before ">" (psql>, mysql>); a token's piece ending in a stray
   // ">" is none (Sol on #1952).
   static const QRegularExpression prompt(QStringLiteral("^(?:[$#%>]|[\\w.-]+@[\\w.-]+:\\S*[$#%]|[a-z][a-z0-9_-]{1,15}[=-]?[>#])$"));
   // Only a setting's name in capitals or snake case after the sign: a wrapped base64url tail can start with a
   // dash and hold an "=" (an Atlassian token's "…-IWk=3029A7EC").
   // ...with a value after it: "-ZXQ4V7A=" is a base64 tail's padding, not a setting (Sol on #1952).
   static const QRegularExpression diffName(QStringLiteral("^[+-](?:[A-Z][A-Z0-9]*(?:_[A-Z0-9]+)+|[A-Z]{3,}|[a-z][a-z0-9]*(?:_[a-z0-9]+)+)[=:][^=\\s\"'`\u201C\u201D\u2018\u2019]"));
   const bool diffStatement=diffName.match(firstWord).hasMatch();
   const bool promptLine=line.size()>lead+1&&prompt.match(firstWord).hasMatch();
   f.statement=assignment.match(firstWord).hasMatch()||empty.match(firstWord).hasMatch()||separated||diffStatement||promptLine||digestLine(line,plain);
   it=facts.insert(key,std::move(f));
  }
  return it.value();
 };
 for(int k=0;k<keys.size();++k){
  const auto& line=lines[keys.at(k)];
  // A PEM private-key block: its BEGIN line, every line after it up to its END
  // line (or while the lines are token-shaped, if END was not read), and END.
  if(begin.match(lineText(line)).hasMatch()){
   QList<int> block=line;
   // #1894: with its END line found below (within 100 lines), the block is every line in between,
   // whatever recognition made of a body line ("MIIEow…" read with a stray mark kept the first one bare).
   int closingAt=-1;for(int j=k+1;j<keys.size()&&j<=k+100&&closingAt<0;++j)if(end.match(lineText(lines[keys.at(j)])).hasMatch())closingAt=j;
   if(closingAt>0){for(int j=k+1;j<=closingAt;++j)block+=lines[keys.at(j)];k=closingAt;out.append(block);why.append(QStringLiteral("pem"));outSpans.emplaceBack();continue;}
   while(k+1<keys.size()){
    const auto& next=lines[keys.at(k+1)];const auto text=lineText(next);
    const bool closing=end.match(text).hasMatch();
    QString joined;bool pieces=true;for(const int i:next){pieces=pieces&&tokenPiece(plain.at(i));joined+=plain.at(i);}
    if(!closing&&!(pieces&&joined.size()>=16))break;
    block+=next;++k;if(closing)break;
   }
   out.append(block);why.append(QStringLiteral("pem"));outSpans.emplaceBack();continue;
  }
  if(end.match(lineText(line)).hasMatch()){out.append(line);why.append(QStringLiteral("pem"));outSpans.emplaceBack();continue;}
  // #1894: a certificate or a public key block is public: its lines stay visible up to its END line.
  {static const QRegularExpression publicBegin(QStringLiteral("[-\u2014\u2013~_=.]{2,} ?BEGIN\\b[A-Z0-9 ]*(?:CERTIFICATE|PUBLIC ?KEY)[A-Z0-9 ]*")),publicEnd(QStringLiteral("[-\u2014\u2013~_=.]{2,} ?END\\b[A-Z0-9 ]*(?:CERTIFICATE|PUBLIC ?KEY)[A-Z0-9 ]*"));
   // Its own END (CERTIFICATE with CERTIFICATE), and no BEGIN of any block between: otherwise it is
   // read line by line as any text (Sol on #1903).
   const auto opened=publicBegin.match(lineText(line));
   if(opened.hasMatch()){
    // The whole label (TRUSTED CERTIFICATE is not CERTIFICATE).
    const auto labelOf=[](const QString& marker,const QString& word){const auto at=marker.indexOf(word);return marker.mid(at+word.size()).simplified();};
    const auto label=labelOf(opened.captured(),QStringLiteral("BEGIN"));
    int j=k+1;bool closed=false;
    for(;j<keys.size()&&j<=k+100;++j){
     const auto text=lineText(lines[keys.at(j)]);
     if(begin.match(text).hasMatch()||publicBegin.match(text).hasMatch())break;
     const auto shut=publicEnd.match(text);
     if(shut.hasMatch()){closed=labelOf(shut.captured(),QStringLiteral("END"))==label;break;}
    }
    if(closed){k=j;continue;}
   }}
  for(const auto& segment:segments(line,plain,candidates,true))add(structuralMatches(segment,plain,candidates,urlCovered),QStringLiteral("structural"));
  add(wrappedWebhookMatches(keys,k,lines,plain,candidates,shown,hasConfidence),QStringLiteral("structural"));
  // #1941, #3789: labelled values beside or below their label (including hyphen-wrapped values),
  // command-line flags and cookies.
  {QList<QList<int>> following;
   for(int f=k+1;f<keys.size()&&following.size()<4;++f)following.append(lines[keys.at(f)]);
   add(labelledMatches(line,k+1<keys.size()?lines[keys.at(k+1)]:QList<int>{},plain,candidates,true,following),QStringLiteral("labelled"));}
  add(commandMatches(line,plain,candidates),QStringLiteral("command"));
  const auto lineSegments=segments(line,plain,candidates,false,&shown);
  // Whether the row names a digest at all, worked out once; where each word sits on it, for the label
  // beside a run (below).
  std::optional<bool> rowDigest;QHash<int,int> position;
  // Whether the row holds an SSH public key's type word, worked out once (Sol on #1954: a row of thousands
  // of segments read it once a segment).
  const bool sshPublic=std::any_of(line.cbegin(),line.cend(),[&](int w){static const QRegularExpression ssh(QStringLiteral("^[\"'`\u201C\u2018]?(?:ssh-(?:rsa|ed25519|dss)|ecdsa-sha2-|sk-(?:ssh|ecdsa)-)"));return ssh.match(plain.at(w)).hasMatch();});
  for(int s=0;s<lineSegments.size();++s){
   const auto& segment=lineSegments.at(s);
   QList<Found> found;segmentMatches(segment,0,int(segment.words.size())-1,found,&candidates,hasConfidence);
   // Where each "data:" starts in the segment and the one place a data: URI from it can end: past its
   // media type, which runs to the first character outside [a-z/+.-] as the publishable pattern reads it
   // caselessly (ASCII letters, and the long s and Kelvin sign that fold to s and k), then ";base64,".
   // Found once for the publishable check below (#2112).
   QList<QPair<int,int>> dataAt;
   for(auto i=segment.text.indexOf(QLatin1String("data:"),0,Qt::CaseInsensitive);i>=0;i=segment.text.indexOf(QLatin1String("data:"),i+1,Qt::CaseInsensitive)){
    auto e=i+5;
    while(e<segment.text.size()){const auto c=segment.text.at(e);if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||c=='/'||c=='+'||c=='.'||c=='-'||c==QChar(0x17f)||c==QChar(0x212a)))break;++e;}
    dataAt.append({int(i),int(e)+8});
   }
   // #1895: a hex run with a hash word on its line (a "Git SHA" or "SHA-256" label cell, "commit",
   // "sha256:") is a digest, not a key, unless a secret word is on the line too. With no word either
   // way it stays covered: a hash and a hex secret look the same.
   // #1894: public material stays visible: a run or a JSON web token right after a publishable key's
   // prefix (pk_live_, pk_test_, sb_publishable_, Mapbox's pk.) or inside a data: URI, and the base64
   // of an SSH public key (ssh-ed25519 AAAA…).
   {static const QRegularExpression publishable(QStringLiteral("(?:pk[_,.](?:live|test)[_,.]|sb[_,.]publishable[_,.]|(?:^|[^A-Za-z0-9])pk[.,]|data:[a-z/+.-]+;base64,)$"),QRegularExpression::CaseInsensitiveOption);
    found.erase(std::remove_if(found.begin(),found.end(),[&](const Found& f){
     if(f.length>0&&!f.dotted)return false;
     const int at=f.prefix>=0?f.prefix:segment.starts.at(f.from);
     // ...or holding one in its first piece ("STRIPE_PUBLISHABLE_KEY=pk_live_…" is one word).
     static const QRegularExpression publishableIn(QStringLiteral("(?:^|[^A-Za-z0-9])(?:pk[_,.](?:live|test)[_,.]|sb[_,.]publishable[_,.]|pk[.,]ey)"),QRegularExpression::CaseInsensitiveOption);
         const int runEnd=f.to+1<segment.starts.size()?segment.starts.at(f.to+1):int(segment.text.size());
     const int firstEnd=f.from+1<segment.starts.size()?segment.starts.at(f.from+1):int(segment.text.size());
     const auto run=segment.text.mid(at,qMax(0,runEnd-at));
     // Each exemption only for the public payload itself: the publishable prefix in the run's first
     // piece, an SSH key's AAAA… blob (Sol on #1903).
     static const QRegularExpression blob(QStringLiteral("^[\"'`]?(?:ssh-(?:rsa|ed25519|dss)|ecdsa-sha2-[a-z0-9]+|sk-(?:ssh|ecdsa)-[a-z0-9@.-]+)?AAAA[A-Za-z0-9+/]"));
     // #1940: a public run may follow up to two short label words the run took in ("4" "integrity"
     // "sha512-…"): letters or digits alone, under 12, lowercase after the first.
     bool shown=f.length==0&&publicRun(run);
     for(int p=f.from;!shown&&f.length==0&&p<f.to&&p<f.from+2;++p){
      static const QRegularExpression label(QStringLiteral("^[A-Za-z0-9][a-z0-9]{0,11}$"));
      if(!label.match(plain.at(segment.words.at(p))).hasMatch())break;
      const auto rest=segment.text.mid(segment.starts.at(p+1),qMax(0,runEnd-segment.starts.at(p+1)));
      shown=publicRun(rest);
     }
     // A publishable prefix ends where the run starts: a few characters, or a data: URI from its "data:"
     // on when the run starts where that URI can end. Only that much of the text before the run is
     // searched (#2112: the whole line before each run cost a long line's square), never from inside a
     // surrogate pair. A cut that starts later than the line can't pass for its start: no prefix is 32
     // characters, and a data: URI doesn't start with pk. Only the last "data:" before the run can end
     // there: an earlier one's media type stops at the later one's colon.
     qsizetype from=qMax(0,at-32);
     {const auto d=std::lower_bound(dataAt.cbegin(),dataAt.cend(),QPair<int,int>{at,0});if(d!=dataAt.cbegin()&&at==std::prev(d)->second)from=qMin<qsizetype>(from,std::prev(d)->first);}
     if(from>0&&segment.text.at(from).isLowSurrogate())--from;
     return publishable.match(segment.text.mid(from,at-from)).hasMatch()||publishableIn.match(segment.text.mid(at,qMax(0,firstEnd-at))).hasMatch()||(sshPublic&&f.length==0&&blob.match(run).hasMatch())||shown||(f.dotted&&unsignedJwt(segment.text.mid(f.prefix,runEnd-f.prefix)));
    }),found.end());}
   // #1940: a hash word names a digest in the run's own segment or in the label beside it: up to three
   // words and 32 characters either side ("SHA-256", "Git SHA", "checksum":, ENV['hash'] ||=), none
   // holding hex of its own and none a column away (30 characters), never in another window on the same
   // row (tmux, tiling: a "commit <sha>" left of a hex secret ends at its sha). A secret word anywhere on
   // the row still keeps the run covered.
   if(!found.isEmpty()&&!rowDigest)rowDigest=digestLine(line,plain);
   if(!found.isEmpty()&&*rowDigest){
   if(position.isEmpty())for(int j=0;j<line.size();++j)position.insert(line.at(j),j);
   QList<int> near=segment.words;
   {static const QRegularExpression hex(QStringLiteral("[0-9a-fA-F]{7,}"));
    const auto glyphOf=[&](int w){return double(candidates.at(w).rect.width())/qMax<qsizetype>(1,plain.at(w).size());};
    const auto beside=[&](int from,int step){
     qsizetype characters=0;
     for(int j=from+step,count=0;j>=0&&j<line.size()&&count<3;j+=step,++count){
      const int w=line.at(j),inner=line.at(j-step);
      const int gap=step<0?candidates.at(inner).rect.left()-candidates.at(w).rect.right():candidates.at(w).rect.left()-candidates.at(inner).rect.right();
      characters+=plain.at(w).size();
      if(hex.match(plain.at(w)).hasMatch()||characters>32||gap>30*qMax(glyphOf(w),glyphOf(inner)))break;
      if(step<0)near.prepend(w);else near.append(w);
     }
    };
    beside(position.value(segment.words.first()),-1);beside(position.value(segment.words.last()),1);}
   if(digestLine(near,plain))found.erase(std::remove_if(found.begin(),found.end(),[&](const Found& f){
    if(f.length>0)return false;
    const int from=segment.starts.at(f.from),to=f.to+1<segment.starts.size()?segment.starts.at(f.to+1):int(segment.text.size());
    return hexRun(segment.text.mid(from,to-from));
   }),found.end());
   }
   if(found.isEmpty())continue;
   // A segment with a token in it is marked whole: recognition splits a token
   // into pieces whose ends often fail a test on their own. Only ordinary words
   // at either end, outside what matched, are left out ("Bearer", "(expires
   // next week)."): no digit, no capital after the first letter, under 12 letters.
   {
    const auto plainWord=[&](int piece){
     const auto& text=plain.at(segment.words.at(piece));QString letters;for(const auto c:text)if(c.isLetterOrNumber())letters+=c;
     if(letters.size()>=12)return false;
     for(qsizetype i=0;i<letters.size();++i)if(letters.at(i).isDigit()||(i>0&&letters.at(i).isUpper()))return false;
     return true;
    };
    int core=int(segment.words.size()),coreEnd=-1;Found last;for(const auto& f:std::as_const(found)){core=qMin(core,f.from);if(f.to>coreEnd){coreEnd=f.to;last=f;}}
    int a=0,b=int(segment.words.size())-1;
    while(a<core&&plainWord(a))++a;
    // #1875: a JSON web token found by its payload lost its head to recognition. The short words
    // just before what is kept that join into the head as read ("ley" "JhbGci0i", "ley" "Jhb",
    // "ky" "JhbGci…", "Jew" "hbGci…", "ley)" "hbGci…") are the token's: kept, up to three words and
    // nine characters, unless the first word kept already starts with the head ("eyewear" "|eyfhbGci…").
    static const QRegularExpression head(QStringLiteral("^(?:[lI|1!jJ[{]?[\"'\u201C\u2018]?e[yw]|[kb]y)[A-Za-z0-9_)\\]}|-]*$"));
    static const QRegularExpression headStart(QStringLiteral("^(?:[lI|1!jJ[{]?[\"'\u201C\u2018]?e[yw]|[kb]y)"));
    if(a<int(segment.words.size())&&!headStart.match(plain.at(segment.words.at(a))).hasMatch()
       &&std::any_of(found.cbegin(),found.cend(),[&](const Found& f){return f.from==core&&f.payload;})){
     QString joined;
     for(int j=a-1;j>=qMax(0,a-3);--j){joined.prepend(plain.at(segment.words.at(j)));if(joined.size()>9)break;if(head.match(joined).hasMatch()){a=j;break;}}
    }
    while(b>coreEnd&&plainWord(b))--b;
    QList<int> words=segment.words.mid(a,b-a+1);
    // A token the line wrapped: the next line's first segment, when it starts
    // the line and is token-shaped, belongs to it.
    // #1820: a token soft-wrapped over several lines (a JWT in an editor) takes each following line
    // while that line is all token and the token runs on; a short remainder ("08edc") counts too.
    // #1850: the quote the token's line opens and leaves open ("SIGNING_HEX =" then "\"6311…343"),
    // which a short remainder of the token closes on the next line ("edc\"", "edc\")," ).
    // Recognition reads the closing quote straight or curly ("edc\u201D" in 82 of the 101 misses
    // measured with a straight one only), so each opening quote closes with any of its forms.
    // A quote is open when its family (straight and curly forms together, and a prime with the single
    // quotes) is counted an odd number of times on the token's line.
    QString closing;
    {
     QString first;for(const int w:words)first+=plain.at(w);
     const auto odd=[&](const QString& family){qsizetype n=0;for(const auto c:std::as_const(first))if(family.contains(c))++n;return n%2==1;};
     for(const auto& family:{QStringLiteral("\"\u201C\u201D"),QStringLiteral("'\u2018\u2019\u2032"),QStringLiteral("`")})if(odd(family)){closing=family;break;}
    }
    // #1856: a prefixed token of bounded length takes wrapped remainders only
    // up to half again its nominal length, counted from its prefix (a JSON web
    // token has no bound), and never a line that holds a card, an address or
    // another token of its own: a token ending its line took the two card lines
    // below it as one key. A hex or base64 run that holds a card itself is card
    // lines read as a key (#1846): it takes only more lines of card digits,
    // which hold the misread cards (Luhn fails) it covers, or the tail of a
    // hex fragment after the card. A hex or base64 run after the card on its line is a token of its
    // own, followed as any is.
    // #1859: and only a line that a wrap would leave: right below, within about
    // a line's pitch (word boxes are shorter than the pitch), starting no
    // further right than the line above (an editor's wrap indent is up to four
    // characters).
    bool ownLine=false,hexAfter=false;
    if(last.length==0){
     const auto run=segment.words.mid(last.from,last.to-last.from+1);QSet<int> cards;
     if(otherMatch(run,plain,candidates,&cards)&&!cards.isEmpty()){
      qsizetype after=-1;for(qsizetype i=0;i<run.size();++i)if(cards.contains(run.at(i)))after=i;
      QString rest;for(qsizetype i=after+1;i<run.size();++i)rest+=plain.at(run.at(i));
      ownLine=!hexRun(rest)&&!base64Run(rest);
      // Hex as recognition misreads it, after any opening quote.
      static const QString quotes=QStringLiteral("\"'`\u201C\u2018\u00AB");
      qsizetype from=0;while(from<rest.size()&&quotes.contains(rest.at(from)))++from;
      hexAfter=from<rest.size()&&std::all_of(rest.cbegin()+from,rest.cend(),[](QChar c){c=hexConfusions().value(c,c);return c.isDigit()||(c>='a'&&c<='f')||(c>='A'&&c<='F');});
     }
    }
    const auto box=[&](const QList<int>& line){QRect r;int characters=0,inked=0;for(const int i:line){r=r.united(candidates.at(i).rect);characters+=int(plain.at(i).size());inked+=candidates.at(i).rect.width();}return std::pair{r,double(inked)/qMax(1,characters)};};
    int used=last.length>0?int(segment.text.size())-last.prefix:0;
    QString ending=segment.text;
    // A JSON web token with its header, payload and signature dots read is whole: a token on the
    // next line is another one (Sol on #1883). Counted from its prefix, so a dotted label before it
    // ("auth.session.jwt=") does not count, plus the header's dot of a token found by its payload.
    int dots=0;if(last.dotted){const auto token=segment.text.mid(last.prefix);dots=int(token.count('.')+token.count(','))+(last.payload?1:0);}
    // #3791: a token inside an open URL authority ("https://ci:github_pat_…") has not yet reached
    // "@host" on this line, so a wrapped continuation on the next line may end at "@host[/path]".
    bool urlOpen=false;
    if(!ownLine){
     const int tokenAt=last.prefix>=0?last.prefix:segment.starts.at(last.from);
     static const QRegularExpression scheme(QStringLiteral("(?i)(?:https?|git|ssh|ftps?|sftp|wss?|postgres(?:ql)?|mysql|mariadb|mongodb(?:\\+srv)?|rediss?|amqps?|svn|socks5h?|proxy):/{1,2}"));
     static const QString separators=QStringLiteral("=:,\"'`(<[\u201C\u2018");
     qsizetype authority=-1;
     for(auto it=scheme.globalMatch(segment.text);it.hasNext();){
      const auto m=it.next();
      if(m.capturedEnd()>tokenAt)break;
      const int at=int(m.capturedStart());
      if(pieceStart(segment,at)||(at>0&&separators.contains(segment.text.at(at-1))))authority=m.capturedEnd();
     }
     if(authority>=0){
      const auto span=QStringView(segment.text).mid(authority);
      urlOpen=!span.contains('@')&&!span.contains('/')&&!span.contains('?')&&!span.contains('#');
     }
    }
    for(int follow=k+1;follow<keys.size()&&words.last()==lines[keys.at(follow-1)].last();++follow){
     const auto& nextLine=lines[keys.at(follow)];
     {const auto [above,character]=box(lines[keys.at(follow-1)]);const auto below=box(nextLine).first;
      if(below.top()<=above.top()||below.top()-above.top()>3*qMax(above.height(),below.height())||below.left()>above.left()+4.5*character)break;}
     auto& nextFacts=factsOf(keys.at(follow));const auto& next=nextFacts.segments;
     // A remainder of letters alone that closes the quote the token opened: the next line's first
     // word, at most seven token characters, then the closing quote and only closing brackets or
     // separators ("edc\");"). Checked first, since its punctuation can keep it from being a token piece.
     if(!closing.isEmpty()&&follow==k+1){
      const auto& tailWord=plain.at(nextLine.first());
      qsizetype at=-1;for(qsizetype i=0;i<tailWord.size()&&at<0;++i)if(closing.contains(tailWord.at(i)))at=i;
      static const QRegularExpression alphabet(QStringLiteral("^[A-Za-z0-9+/=_-]{1,7}$")),after(QStringLiteral("^[)\\]};,]*$"));
      if(at>0&&alphabet.match(tailWord.left(at)).hasMatch()&&after.match(tailWord.mid(at+1)).hasMatch()){words.append(nextLine.first());break;}
     }
     // #3791: a wrapped token inside an open URL authority may end on this line at "@host[/path]".
     // Judge only the token tail before "@" so the host and path neither trip the lowercase-prose
     // and length caps nor reject the wrap via the email rule on "<tail>@host".
     if(urlOpen&&!nextFacts.pem&&!nextFacts.statement){
      static const QRegularExpression number(QStringLiteral("^\\d{1,5}$"));
      const bool fromSegment=!next.isEmpty()&&next.first().words.first()==nextLine.first();
      if(!(nextFacts.numbered&&number.match(plain.at(line.first())).hasMatch())&&(fromSegment||!shown.contains(nextLine.first()))){
       const QString& candidate=fromSegment?next.first().text:plain.at(nextLine.first());
       const qsizetype at=candidate.indexOf('@');
       if(at>0){
        const auto tokenTail=candidate.left(at);
        const int hostPiece=fromSegment?pieceAt(next.first(),qMin(int(candidate.size())-1,int(at+1))):0;
        const int hostEnd=fromSegment&&hostPiece+1<next.first().starts.size()?next.first().starts.at(hostPiece+1):int(candidate.size());
        const auto hostRest=candidate.mid(at+1,qMax<qsizetype>(0,hostEnd-(at+1)));
        static const QRegularExpression urlHost(QStringLiteral("^(?:[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?(?:\\.[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?)+|localhost)(?::\\d{1,5})?(?:[/?#].*|[)\"'`\\]};,\u201D\u2019\u00BB]*)$"),QRegularExpression::CaseInsensitiveOption);
        static const QRegularExpression tailChars(QStringLiteral("^[A-Za-z0-9+/=_-]+$"));
        bool tailDigit=false,tailUpper=false;
        for(const auto c:tokenTail){tailDigit=tailDigit||c.isDigit();tailUpper=tailUpper||c.isUpper();}
        const auto shape=wordShape(tokenTail);
        const bool shortUrlTail=tokenTail.size()>=1&&tokenTail.size()<8&&last.length>0&&!last.dotted&&used<last.length&&used+tokenTail.size()<=last.length+4&&tailChars.match(tokenTail).hasMatch()&&(hostRest.contains('/')||hostRest.contains(':'));
        const bool longUrlTail=tokenTail.size()>=8&&(tailDigit||tailUpper)&&shape.odd>shape.ordinary&&!shape.spoken&&tokenTail.size()<=qMax(8,int(segment.text.size()))+2&&tokenPiece(tokenTail);
        const bool withinLength=last.length==0||last.dotted||used+tokenTail.size()<=last.length*3/2;
        const int endPiece=fromSegment?pieceAt(next.first(),at-1):0;
        const bool ownPrefix=fromSegment&&std::any_of(ownOf(nextFacts).cbegin(),ownOf(nextFacts).cend(),[&](const Found& f){return f.length>0&&f.from<=endPiece;});
        if(!ownPrefix&&urlHost.match(hostRest).hasMatch()&&withinLength&&(longUrlTail||shortUrlTail)){
         if(fromSegment)for(int p=0;p<=endPiece;++p)words.append(next.first().words.at(p));
         else words.append(nextLine.first());
         break;
        }
       }
      }
     }
     if(next.isEmpty()||next.first().words.first()!=nextLine.first()||nextFacts.pem)break;
     // A new statement, or beside a line number on the token's own line another numbered line.
     {static const QRegularExpression number(QStringLiteral("^\\d{1,5}$"));
      if(nextFacts.statement||(nextFacts.numbered&&number.match(plain.at(line.first())).hasMatch()))break;}
     // The remainder of a token, not a line of words: a digit or a capital,
     // and few letters in lowercase runs of five or more.
     const auto& tail=next.first().text;const bool digit=nextFacts.digit,upper=nextFacts.upper;const qsizetype lowercase=nextFacts.lowercase;
     // A short remainder is one recognized word on its own, as a wrap leaves it, never words run together ("id42 ok").
     // ...and it ends the token where a wrap would: a closing quote, bracket or separator ("08edc\"").
     static const QString terminators=QStringLiteral("\"'`)]};,\u201D\u2019\u00BB");
     const auto& lastWord=plain.at(next.first().words.last());
     const bool shortTail=tail.size()>=3&&tail.size()<8&&digit&&!nextFacts.longWord&&next.first().words.size()==1&&!lastWord.isEmpty()&&terminators.contains(lastWord.back());
     if(!((tail.size()>=8||shortTail)&&(digit||upper)&&lowercase*10<=tail.size()*3&&tail.size()<=qMax(8,int(segment.text.size()))+2))break;
     if(last.length>0&&!last.dotted&&used+tail.size()>last.length*3/2)break;
     if(ownLine){
      // More card digits, or the hex run's own wrapped tail ("5ad015a3"), never words such as "SIGNING_HEX =".
      static const QRegularExpression hexTail(QStringLiteral("^[0-9A-Fa-f]+[\"'`)\\]};,\u201D\u2019\u00BB]*$"));
      int count=0;for(const int w:next.first().words)count+=digits(digitView(plain.at(w)));
      if(count<13&&!(hexAfter&&digit&&hexTail.match(tail).hasMatch()))break;
     }
     else if(otherOf(nextFacts))break;
     {const auto& own=ownOf(nextFacts);
      // A JSON web token wrapped just after one of its dots starts its next line with "eyJ"; one
      // wrapped inside its header (read as a JWT or a base64 run above) shows its payload's eyJ on
      // the next line (#1875).
      const bool part=last.dotted&&(ending.endsWith('.')||ending.endsWith(','));
      if(std::any_of(own.cbegin(),own.cend(),[&](const Found& f){return f.length>0&&!(((part&&dots<=2)||((last.length==0||(last.dotted&&dots<2))&&f.payload))&&f.dotted);}))break;}
     used+=int(tail.size());ending=tail;
     if(urlOpen&&(tail.contains('@')||tail.contains('/')||tail.contains('?')||tail.contains('#')))urlOpen=false;
     // A remainder ends at the quote that closes the token ("…==”" "// note" stays out).
     {bool closed=false;
      for(const int w:next.first().words){words.append(w);const auto& t=plain.at(w);if(!closing.isEmpty()&&!t.isEmpty()&&(closing.contains(t.back())||(t.size()>1&&closing.contains(t.at(t.size()-2))&&QStringLiteral(",;)]}").contains(t.back())))){closed=true;break;}}
      if(closed)break;}
     if(next.first().words.last()!=nextLine.last())break;
    }
    // #3779: when a single-word base64/hex run fired solely because of a URL query password value
    // already covered by urlPasswordMatches(), keep the sub-word span so the rest of the link stays
    // readable. If the rest of the word still holds a secret run (or a prefix/JWT), cover it whole.
    const bool pureRun=std::all_of(found.cbegin(),found.cend(),[](const Found& f){return f.length==0;});
    if(pureRun&&words.size()==1&&urlSpansByWord.contains(words.first())){
     const int w=words.first();
     QString stripped=plain.at(w);
     auto spList=urlSpansByWord.value(w);
     std::sort(spList.begin(),spList.end(),[](const WordSpan& a,const WordSpan& b){return a.from>b.from;});
     for(const auto& sp:std::as_const(spList))if(sp.from>=0&&sp.to<=stripped.size()&&sp.from<sp.to)stripped.remove(sp.from,sp.to-sp.from);
     Segment probe;probe.words={w};probe.starts={0};probe.text=stripped;
     QList<Found> restFound;segmentMatches(probe,0,0,restFound,&candidates,hasConfidence);
     if(restFound.isEmpty())continue;
    }
    out.append(words);
    {QStringList rules;for(const auto& f:std::as_const(found))rules.append(f.payload||(f.dotted&&f.kind>=0)?QStringLiteral("jwt"):f.kind>=0?QStringLiteral("prefix.%1").arg(f.kind):QStringLiteral("run"));
     rules.removeDuplicates();why.append(rules.join(','));outSpans.emplaceBack();}
   }
  }
 }
 // #1941: 2FA setup keys, recovery codes and numbered seed phrases, read over rows.
 add(twoFactorMatches(lines,plain,candidates),QStringLiteral("two_factor"));
 // #1894: matches that share a word are one secret (a token and the assignment it is the value of),
 // joined in one pass over their words (#1897: overlapping wrap chains make many such matches).
 {QList<int> parent(out.size());std::iota(parent.begin(),parent.end(),0);
  const auto root=[&](int i){while(parent[i]!=i){parent[i]=parent[parent[i]];i=parent[i];}return i;};
  QHash<int,int> owner;
  for(int i=0;i<out.size();++i)for(const int w:out.at(i)){const auto it=owner.constFind(w);if(it==owner.cend())owner.insert(w,i);else parent[root(i)]=root(it.value());}
  QMap<int,KeyMatch> merged;
  QMap<int,QSet<int>> wholeWords;
  for(int i=0;i<out.size();++i){
   const int r=root(i);auto& match=merged[r];match.words+=out.at(i);
   for(const auto& rule:why.at(i).split(','))if(!match.rules.contains(rule))match.rules.append(rule);
   QSet<int> spanned;for(const auto& sp:outSpans.at(i)){spanned.insert(sp.word);match.spans.append(sp);}
   for(const int w:out.at(i))if(!spanned.contains(w))wholeWords[r].insert(w);
  }
  QList<KeyMatch> joined;
  for(auto it=merged.begin();it!=merged.end();++it){
   auto& match=it.value();const auto& whole=wholeWords[it.key()];
   std::sort(match.words.begin(),match.words.end());match.words.erase(std::unique(match.words.begin(),match.words.end()),match.words.end());
   match.spans.erase(std::remove_if(match.spans.begin(),match.spans.end(),[&](const WordSpan& s){return whole.contains(s.word);}),match.spans.end());
   if(match.spans.size()>1){
    std::sort(match.spans.begin(),match.spans.end(),[](const WordSpan& a,const WordSpan& b){return a.word!=b.word?a.word<b.word:a.from<b.from;});
    QList<WordSpan> coalesced;
    for(const auto& sp:std::as_const(match.spans)){
     if(!coalesced.isEmpty()&&coalesced.last().word==sp.word&&sp.from<=coalesced.last().to)coalesced.last().to=qMax(coalesced.last().to,sp.to);
     else coalesced.append(sp);
    }
    match.spans=std::move(coalesced);
   }
   joined.append(match);
  }
  return joined;}
}
struct Rule {QString category;QRegularExpression pattern;std::function<bool(const QString&)> valid;int view=0;};
// Grouped as a card is printed (4-4-4-4, with an optional short fifth group, or 4-6-5), with one separator
// throughout and a first digit that isn't 0 (a card number never starts with 0; 0044 … is a dialling prefix):
// a card number, valid or not, never a phone number (#1820).
bool cardShaped(const QString& text){
 static const QRegularExpression shape(R"(^(?:[1-9]\d{3}([ -])\d{4}\1\d{4}\1\d{4}(?:\1\d{1,3})?|[1-9]\d{3}([ -])\d{6}\2\d{5})$)");
 return shape.match(text.trimmed()).hasMatch();
}
// #1895: an ISBN-13 (978 or 979, its check digit right) is a book's number, never a card or a phone.
bool isbn13(const QString& text) {
 QString d;for(const auto c:text)if(c.isDigit())d+=c;
 if(d.size()!=13||!(d.startsWith(QLatin1String("978"))||d.startsWith(QLatin1String("979"))))return false;
 int sum=0;for(int i=0;i<13;++i)sum+=d.at(i).digitValue()*(i%2?3:1);
 return sum%10==0;
}
// #1939: the digit groups of a number, split at its spaces and dashes.
QList<QStringView> numberGroups(const QString& text) {
 QList<QStringView> out;qsizetype start=-1;
 for(qsizetype i=0;i<=text.size();++i){
  const bool digit=i<text.size()&&text.at(i).isDigit();
  if(digit&&start<0)start=i;else if(!digit&&start>=0){out.append(QStringView(text).mid(start,i-start));start=-1;}
 }
 return out;
}
// #1939: a row of counted numbers is no card or phone: calendar days (17 18 19 20 21), year headers
// (2023 2024 2025 2026) and axis ticks (0 20 40 60 80). Three groups or more stepping by one, or by a
// multiple of five, all of them or four in a row (a week number before the days), or calendar days read
// into the next grid (below). A step of zero is a repeated group (5555 5555 ...) and stays,
// as do other steps (01 23 45 67 89).
bool countedRow(const QString& text) {
 const auto groups=numberGroups(text);
 if(groups.size()<3)return false;
 QList<qint64> values;for(const auto& g:groups){if(g.size()>9)return false;values.append(g.toLongLong());}
 const auto counted=[](qint64 step){return step!=0&&(std::abs(step)==1||std::abs(step)%5==0);};
 int run=1;qint64 step=0;
 for(qsizetype i=1;i<values.size();++i){
  const auto d=values.at(i)-values.at(i-1);
  if(i>1&&d==step&&counted(d))++run;else run=counted(d)?2:1;
  step=d;
  if(run>=4||(run>=3&&run==i+1&&i+1==values.size()))return true;
 }
 // Calendar cells read with the next grid's first day (a month beside another wraps into it:
 // 16 17 18 17): days (1 to 31) that start with three or more in a row, then at most one smaller day,
 // or after one week number (48 28 29 30) run to the end. A phone in pairs with a run inside it
 // (06 12 13 14 78, 06 42 43 44 36, 06 12 13 14 08) stays a number.
 if(std::all_of(groups.cbegin(),groups.cend(),[](QStringView g){return g.size()<=2;})){
  const auto day=[](qint64 v){return v>=1&&v<=31;};
  for(const qsizetype from:{0,1}){
   if(from==1&&(values.size()<4||values.first()<1||values.first()>53))continue;
   if(!std::all_of(values.cbegin()+from,values.cend(),day))continue;
   qsizetype days=from+1;while(days<values.size()&&values.at(days)==values.at(days-1)+1)++days;
   // After a week number the days run to the end; without one, one smaller day may follow.
   if(days-from>=3&&(days==values.size()||(from==0&&days+1==values.size()&&values.last()<values.at(days-1))))return true;
  }
 }
 return false;
}
// #1939: a card read across several words is printed in groups of four or more (4-4-4-4, 4-6-5 and the
// like, or groups recognition joined: 41111111 1111 1111), with a shorter last group allowed, and
// recognition may move digits across one space inside it (4111 11 111111 1111, 411 11111 1111 1111):
// one shorter group of two or three digits (three when it is the first). More short groups (calendar
// cells, a date and time) are no card. A run of more than eight is the end of a card after groups of
// four (4111 111111111111) or a card with its tail split off (25285945833551 94, a rotated card on the
// x3 page; 411111111111 1111); a phone's 273 before a 16-digit card, or an EAN-13 before a date, is
// none. A number read as one word stays as it was.
bool cardGrouping(const QString& text) {
 if(!text.contains(' ')||cardShaped(text))return true;
 const auto groups=numberGroups(text);
 int shorter=0;
 for(qsizetype i=0;i<groups.size();++i){
  // A run of more than eight: the last group after groups of four or more, or the first with a tail of
  // at most three split off (four after twelve).
  if(groups.at(i).size()>8){
   const bool last=i+1==groups.size()&&std::all_of(groups.cbegin(),groups.cbegin()+i,[](QStringView g){return g.size()>=4;});
   const bool head=i==0&&groups.size()==2&&(groups.last().size()<=3||(groups.last().size()==4&&groups.first().size()==12));
   if(!last&&!head)return false;
  }
  if(i+1<groups.size()&&groups.at(i).size()<4){if(groups.at(i).size()<(i==0?3:2))return false;++shorter;}
 }
 return shorter<=1;
}
// #2076: a date with its time, as file names, logs and timestamps print them, is no number to call or
// card: put.gd's own capture names (2026-11-24-21-54-26), ISO and log dates with a dashed, dotted or
// spaced time (2026-11-24 21.54.26), day or month first (24/11/2026 21-54-26), compact (20261124-215426)
// and a millisecond tail (…-26-123, three or six digits). The date must be a real one (a year 1900 to
// 2099) and the time one (hours to 23, minutes and seconds to 59). Only an ISO date may have its hour
// alone (2026-11-22 14); a day- or month-first date needs its minutes too, so a phone's pairs read
// together (Tel 06-12-2026-21) stay a phone. A date spaced like a phone's groups (2026 11 24) counts
// only with its hours and minutes spaced the same way (2026 11 24 21 54), and a compact date only with
// its time, so a phone's digits that merely could be a date stay (Tel 20261124, Tel 1960 11 24 21,
// Tel 2026 11 24 2154). The caller checks that no more digits follow (timestampAt).
bool timestamp(const QString& text) {
 static const QRegularExpression ymd(R"(^((?:19|20)\d\d)([-./ ])(\d{1,2})\2(\d{1,2})(?:([-. ])(.*))?$)"),
  dmy(R"(^(\d{1,2})([-./ ])(\d{1,2})\2((?:19|20)\d\d)(?:([-. ])(.*))?$)"),
  compact(R"(^((?:19|20)\d\d)(\d\d)(\d\d)[-. ](.+)$)"),
  // The time: an hour alone, with minutes and seconds apart (21-54-26, 21.54, 21 54) or together
  // (2154, 215426), and milliseconds or microseconds after the seconds; spaced, apart by spaces alone.
  apart(R"(^(\d{1,2})(?:[-. ](\d\d)(?:[-. ](\d\d)(?:[-.](?:\d{3}|\d{6}))?)?)?$)"),together(R"(^(\d\d)(\d\d)(?:(\d\d)(?:[-.](?:\d{3}|\d{6}))?)?$)"),
  spacedTime(R"(^(\d{1,2}) (\d\d)(?: (\d\d))?$)");
 const auto real=[](int year,int month,int d){return QDate(year,month,d).isValid();};
 enum class Time {Hour,Minutes,Spaced};
 const auto time=[&](const QString& rest,Time need){
  const auto shapes=need==Time::Spaced?QList<const QRegularExpression*>{&spacedTime}:QList<const QRegularExpression*>{&apart,&together};
  for(const auto* shape:shapes){
   const auto t=shape->match(rest);if(!t.hasMatch())continue;
   const bool minutes=!t.captured(2).isEmpty();
   if(t.captured(1).toInt()>23||(need!=Time::Hour&&!minutes))continue;
   if((minutes&&t.captured(2).toInt()>59)||(!t.captured(3).isEmpty()&&t.captured(3).toInt()>59))continue;
   return true;
  }
  return false;
 };
 // A date, then optionally its time after one separator (a spaced date's must be a space).
 const auto dated=[&](const QRegularExpressionMatch& m,bool iso){
  const bool spaced=m.captured(2)==QLatin1String(" ");
  if(m.captured(5).isEmpty())return !spaced;
  if(spaced&&m.captured(5)!=QLatin1String(" "))return false;
  return time(m.captured(6),spaced?Time::Spaced:iso?Time::Hour:Time::Minutes);
 };
 if(const auto m=ymd.match(text);m.hasMatch()&&real(m.captured(1).toInt(),m.captured(3).toInt(),m.captured(4).toInt()))return dated(m,true);
 if(const auto m=dmy.match(text);m.hasMatch()){
  const int a=m.captured(1).toInt(),b=m.captured(3).toInt(),year=m.captured(4).toInt();
  if(real(year,b,a)||real(year,a,b))return dated(m,false);
 }
 if(const auto m=compact.match(text);m.hasMatch()&&real(m.captured(1).toInt(),m.captured(2).toInt(),m.captured(3).toInt()))return time(m.captured(4),Time::Minutes);
 return false;
}
// #2076: ...and only where the number ends with it: a timestamp the pattern cut short of more digit
// groups spaced the way its time is (2026-11-24 06 12 34, then 56 78) is a date and another number,
// not one timestamp. A group set apart some other way is another field (2026-11-24-21-54-26 1234).
bool timestampAt(const QString& text,qsizetype start,qsizetype length) {
 const auto end=start+length;
 if(end+1<text.size()&&!text.at(end).isDigit()&&text.at(end+1).isDigit()){
  qsizetype k=end-1;while(k>start&&text.at(k).isDigit())--k;
  if(k>start&&text.at(k)==text.at(end))return false;
 }
 return timestamp(text.mid(start,length));
}
// #2076: a 14-digit run that is a whole date and time (20261124215421), or 17 with its milliseconds,
// is no card: no card issuer numbers start 19 or 20.
bool compactTimestamp(const QString& text) {
 static const QRegularExpression shape(R"(^((?:19|20)\d\d)(\d\d)(\d\d)([01]\d|2[0-3])([0-5]\d)([0-5]\d)(?:\d{3})?$)");
 const auto m=shape.match(text);
 return m.hasMatch()&&QDate(m.captured(1).toInt(),m.captured(2).toInt(),m.captured(3).toInt()).isValid();
}
// #2076: a word or setting name that names a phone: each part of it split at ".", "_" or "-" (phone.pid,
// tlf, ph.pid, Tel=), as a calling word or with a phone word inside it (mobileNo, userPhone,
// emergencyContact). A word that only holds one by chance (recall) keeps its number: the safe side.
bool namesPhone(const QString& name) {
 static const QRegularExpression word(QStringLiteral("^(?:tel|tele|telefon|telefone|telephone|telefono|tlf|phone|ph|mobile|mobil|mob|movil|cell|cel|celular|handy|fax|msisdn|whatsapp|call|contact|kontakt|number|num|no|nr)$"),QRegularExpression::CaseInsensitiveOption),
  inside(QStringLiteral("tel|phone|mobil|msisdn|whatsapp|handy|contact|call|cell|fax|number"),QRegularExpression::CaseInsensitiveOption);
 static const QRegularExpression parts(QStringLiteral("[._=:#-]+"));
 for(const auto& part:name.split(parts,Qt::SkipEmptyParts))if(word.match(part).hasMatch()||inside.match(part).hasMatch())return true;
 return false;
}
// A card number as the earlier rule read it: 13 to 19 digits, Luhn-valid, no ISBN-13, and (#1939) not
// all zeros (0000 0000 0000 0000 passes Luhn).
bool cardNumber(const QString& m) {QString d;for(const auto c:m)if(c.isDigit())d+=c;return d.size()>=13&&d.size()<=19&&d.count('0')<d.size()&&luhn(d)&&!isbn13(d);}
// #3667: a card number grouped as it is printed, or written whole, that starts and is as long as the cards of a large issuer:
// Visa, Mastercard, American Express, Discover, JCB, UnionPay. Such a number is a card whatever number stands beside it.
bool issuedCard(const QString& text) {
 static const QRegularExpression issuer(QStringLiteral("^(?:4\\d{15}|5[1-5]\\d{14}|2(?:22[1-9]|2[3-9]\\d|[3-6]\\d\\d|7[01]\\d|720)\\d{12}|3[47]\\d{13}|6(?:011|4[4-9]\\d|5\\d\\d|2\\d\\d)\\d{12}|35(?:2[89]|[3-8]\\d)\\d{12})$"));
 QString number;for(const auto c:text)if(c.isDigit())number+=c;
 return issuer.match(number).hasMatch()&&(number.size()==text.size()||cardShaped(text))&&cardNumber(text)&&!countedRow(text);
}
// #3667: the issued cards that the card rule's own spans miss. Narrow cells beside each other are read as one word: the end
// of a card number and the IP address after it ("4111 1111 1111 1111203.0.113.250:8443"). And a number before a card can
// pass the card check with its first groups ("1111 4111 1111 1111 1111"), so its last group is in no match: "found" has
// the matches so far. View 0 gives the words of the cards, 1 and 2 only the words that hold an IPv4 or IPv6 address.
QList<QList<int>> issuedCards(const QList<QString>& plain,const QList<RecognizedWord>& candidates,const QList<QList<int>>& found,int view) {
 static const QRegularExpression v4(QStringLiteral("^(?:(?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)\\.){3}(?:25[0-5]|2[0-4]\\d|1\\d\\d|[1-9]?\\d)(?:/\\d{1,2}|:\\d{1,5})?$")),
  v6(QStringLiteral("^(?:[0-9A-Fa-f]{0,4}:){2,7}[0-9A-Fa-f]{0,4}(?:/\\d{1,3})?$")),digits(QStringLiteral("^\\d[\\d-]*$")),group(QStringLiteral("^\\d{4,6}$")),separator(QStringLiteral("[.:]"));
 // The card that ends with "number", the first part of word i, and starts in it or in a word before it.
 const auto card=[&](int i,QString number){
  QList<int> words{i};
  for(int at=i-1;!issuedCard(number)&&at>=0&&at>=i-3;--at){
   const auto& left=candidates.at(at);const auto& right=candidates.at(at+1);
   if(left.line!=right.line||right.rect.left()<=left.rect.left()||right.rect.left()-left.rect.right()>right.rect.height()||!group.match(plain.at(at)).hasMatch())break;
   number=plain.at(at)+' '+number;words.prepend(at);
  }
  return issuedCard(number)?words:QList<int>{};
 };
 QList<QList<int>> cards;
 for(int i=0;i<plain.size();++i){
  auto word=plain.at(i);if(word.isEmpty()||!word.front().isDigit())continue;
  while(QStringLiteral(",.;)]\"'|").contains(word.back()))word.chop(1);
  const auto end=word.indexOf(separator);
  if(end<0){
   if(view||!digits.match(word).hasMatch())continue;
   const auto words=card(i,word);
   const auto matched=[&](int w){return std::any_of(found.cbegin(),found.cend(),[&](const QList<int>& match){return match.contains(w);});};
   if(!words.isEmpty()&&std::any_of(words.cbegin(),words.cend(),matched))cards.append(words);
   continue;
  }
  const bool dotted=word.at(end)=='.';if(view&&view!=(dotted?1:2))continue;
  // The address's first group has one to three digits, or up to four hexadecimal ones.
  for(auto at=dotted?end-1:end;at>=4&&at>=end-(dotted?3:4);--at){
   const auto address=word.mid(at);if(!digits.match(word.first(at)).hasMatch()||!(dotted?v4:v6).match(address).hasMatch())continue;
   // Beside a card any address will do; by itself it has to be one that IP addresses covers.
   if(view&&!(dotted?validIpv4(address):validIpv6(address.section('/',0,0))))continue;
   const auto words=card(i,word.first(at));if(words.isEmpty())continue;
   cards.append(view?QList<int>{i}:words);break;
  }
 }
 return cards;
}
// #3786: IBAN bank account numbers across all ISO 13616 countries, matched by exact country length
// and ISO 7064 mod-97-10 checksum. Handles compact, space-grouped, 4-char hyphen-grouped, one line
// wrap (within the same column), and O/0 or I/l/1 recognition slips only where the checksum proves it.
QList<QList<int>> ibanMatches(const QList<QString>& plain,const QList<RecognizedWord>& candidates) {
 static const auto lengths=[]{
  std::array<int,26*26> t{};
  constexpr struct {char a,b;int n;} table[]={
   {'A','D',24},{'A','E',23},{'A','L',28},{'A','T',20},{'A','Z',28},
   {'B','A',20},{'B','E',16},{'B','G',22},{'B','H',22},{'B','I',27},{'B','R',29},{'B','Y',28},
   {'C','H',21},{'C','R',22},{'C','Y',28},{'C','Z',24},
   {'D','E',22},{'D','J',27},{'D','K',18},{'D','O',28},
   {'E','E',20},{'E','G',29},{'E','S',24},
   {'F','I',18},{'F','K',18},{'F','O',18},{'F','R',27},
   {'G','B',22},{'G','E',22},{'G','I',23},{'G','L',18},{'G','R',27},{'G','T',28},
   {'H','N',28},{'H','R',21},{'H','U',28},
   {'I','E',22},{'I','L',23},{'I','Q',23},{'I','S',26},{'I','T',27},
   {'J','O',30},
   {'K','W',30},{'K','Z',20},
   {'L','B',28},{'L','C',32},{'L','I',21},{'L','T',20},{'L','U',20},{'L','V',21},{'L','Y',25},
   {'M','C',27},{'M','D',24},{'M','E',22},{'M','K',19},{'M','N',20},{'M','R',27},{'M','T',31},{'M','U',30},
   {'N','I',28},{'N','L',18},{'N','O',15},
   {'O','M',23},
   {'P','K',24},{'P','L',28},{'P','S',29},{'P','T',25},
   {'Q','A',29},
   {'R','O',24},{'R','S',22},{'R','U',33},
   {'S','A',24},{'S','C',31},{'S','D',18},{'S','E',24},{'S','I',19},{'S','K',24},{'S','M',27},{'S','O',23},{'S','T',25},{'S','V',28},
   {'T','L',23},{'T','N',24},{'T','R',26},
   {'U','A',29},
   {'V','A',22},{'V','G',24},
   {'X','K',20},
   {'Y','E',30},
  };
  for(const auto& e:table)t[(e.a-'A')*26+(e.b-'A')]=e.n;
  return t;
 }();
 const auto countryLength=[&](QChar a,QChar b){
  if(a<'A'||a>'Z'||b<'A'||b>'Z')return 0;
  return lengths[(a.unicode()-'A')*26+(b.unicode()-'A')];
 };
 const auto isIbanChar=[](QChar c){return (c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='l';};
 const auto isDash=[](QChar c){const auto u=c.unicode();return u=='-'||u==0x2010||u==0x2011||u==0x2012||u==0x2013||u==0x2212;};
 const auto isBorder=[](const QString& w){return w.size()==1&&QStringLiteral("|\u00A6\u2502\u2503\u2551").contains(w.at(0));};
 const auto mod97Ok=[](const QString& s){
  int d=0;bool nonZeroBban=false;
  for(qsizetype i=0;i<s.size();++i){
   const QChar c=s.at(i);
   if(c>='0'&&c<='9')++d;
   if(i>=4&&c!='0')nonZeroBban=true;
  }
  if(d<6||d*3<s.size()||!nonZeroBban)return false;
  int rem=0;
  for(qsizetype k=0;k<s.size();++k){
   const QChar c=s.at((k+4)%s.size());
   if(c>='0'&&c<='9')rem=(rem*10+(c.unicode()-'0'))%97;
   else if(c>='A'&&c<='Z')rem=(rem*100+(c.unicode()-'A'+10))%97;
   else return false;
  }
  return rem==1;
 };
 const auto validIban=[&](const QString& raw,int target){
  if(raw.size()!=target||countryLength(raw.at(0),raw.at(1))!=target)return false;
  QString base=raw;
  for(int i:{2,3}){
   QChar& c=base[i];
   if(c=='O')c='0';else if(c=='I'||c=='l')c='1';
   if(c<'0'||c>'9')return false;
  }
  const int check=(base.at(2).unicode()-'0')*10+(base.at(3).unicode()-'0');
  if(check<2||check>98)return false;
  for(qsizetype i=4;i<base.size();++i){
   QChar& c=base[i];
   if(c=='l')c='1';
   if(!((c>='A'&&c<='Z')||(c>='0'&&c<='9')))return false;
  }
  if(mod97Ok(base))return true;
  // OCR digit slips (O->0, I->1) in BBAN: first keep O/I next to another uppercase letter (bank codes like INGB, BOFS).
  const auto otherUpper=[](QChar c){return c>='A'&&c<='Z'&&c!='O'&&c!='I';};
  QString contextual=base;
  for(qsizetype i=4;i<contextual.size();++i){
   const QChar c=contextual.at(i);
   if(c!='O'&&c!='I')continue;
   const bool besideLetter=(i>4&&otherUpper(base.at(i-1)))||(i+1<base.size()&&otherUpper(base.at(i+1)));
   if(!besideLetter)contextual[i]=c=='O'?QChar('0'):QChar('1');
  }
  if(contextual!=base&&mod97Ok(contextual))return true;
  QString allDigits=base;
  for(qsizetype i=4;i<allDigits.size();++i){
   if(allDigits.at(i)=='O')allDigits[i]='0';
   else if(allDigits.at(i)=='I')allDigits[i]='1';
  }
  if(allDigits!=base&&allDigits!=contextual&&mod97Ok(allDigits))return true;
  // Bank-code letter slip (0->O, 1->I) in positions 4..7 when at least two other uppercase letters stand there.
  int bankLetters=0;
  for(qsizetype i=4;i<8&&i<contextual.size();++i)if(contextual.at(i)>='A'&&contextual.at(i)<='Z')++bankLetters;
  if(bankLetters>=2){
   for(qsizetype i=4;i<8&&i<contextual.size();++i){
    const QChar c=contextual.at(i);
    if(c!='0'&&c!='1')continue;
    QString flipped=contextual;flipped[i]=c=='0'?QChar('O'):QChar('I');
    if(mod97Ok(flipped))return true;
   }
  }
  return false;
 };
 // Extract IBAN chars from a slice, allowing either no dashes or 4-char hyphenated groups (plus optional trailing wrap dash).
 const auto extractPiece=[&](QStringView view,bool allowWrapDash,bool allowShortLast,QString& out,bool& wrapDash){
  out.clear();wrapDash=false;
  if(view.isEmpty())return false;
  if(allowWrapDash&&isDash(view.back())){
   view.chop(1);wrapDash=true;
   if(view.isEmpty()||isDash(view.back()))return false;
  }
  bool sawDash=false;int groupLen=0;
  for(qsizetype i=0;i<view.size();++i){
   const QChar c=view.at(i);
   if(isDash(c)){
    if(groupLen!=4)return false;
    sawDash=true;groupLen=0;
   }else if(isIbanChar(c)){
    out+=c;++groupLen;
   }else return false;
  }
  if(sawDash){
   if(groupLen==0)return false;
   if(allowShortLast?(groupLen>4):(groupLen!=4))return false;
  }
  return !out.isEmpty();
 };
 struct LineSpan {int from=0,to=0,top=0,bottom=0,height=0;};
 QList<LineSpan> lines;
 for(int i=0;i<candidates.size();++i){
  const auto& r=candidates.at(i).rect;
  if(lines.isEmpty()||candidates.at(i).line!=candidates.at(lines.last().from).line)
   lines.append({i,i+1,r.top(),r.bottom(),r.height()});
  else{
   auto& l=lines.last();l.to=i+1;
   l.top=qMin(l.top,r.top());l.bottom=qMax(l.bottom,r.bottom());l.height=qMax(l.height,r.height());
  }
 }
 QList<int> wordLine(candidates.size(),0);
 for(int li=0;li<lines.size();++li)for(int w=lines.at(li).from;w<lines.at(li).to;++w)wordLine[w]=li;

 QList<QList<int>> out;
 QSet<int> used;
 // Consume words on `lineIdx` starting at `startIdx`, appending to `acc` and `matched` until reaching `target`.
 // Returns 1 if matched `target` and valid, 0 if partial (hit chunk end with < target), -1 if dead end.
 const auto consumeLine=[&](int lineIdx,int startIdx,int target,QString& acc,QList<int>& matched,bool& endedWithDash){
  const int endOfLine=lines.at(lineIdx).to;
  for(int k=startIdx;k<endOfLine;++k){
   if(used.contains(k))return -1;
   if(k>startIdx&&(columnGap(plain,candidates,k)||isBorder(plain.at(k))))return 0;
   if(endedWithDash)return -1;
   const auto& w=plain.at(k);
   // Find leading IBAN-or-dash span in word k.
   qsizetype stop=0;
   while(stop<w.size()){
    const QChar c=w.at(stop);
    if(isIbanChar(c))++stop;
    else if(isDash(c)&&stop>0&&stop+1<w.size()&&isIbanChar(w.at(stop+1)))++stop;
    else break;
   }
   const bool atChunkEnd=(k+1==endOfLine)||columnGap(plain,candidates,k+1)||isBorder(plain.at(k+1));
   const bool trailingWrapDash=atChunkEnd&&stop>0&&stop+1==w.size()&&isDash(w.at(stop));
   const bool wholeWord=(stop==w.size())||trailingWrapDash;
   // Check if stopping at `stop` hits exact target length with a clean trailing boundary.
   const bool cleanTrail=stop<w.size()?!w.at(stop).isLetterOrNumber()&&!(isDash(w.at(stop))&&stop+1<w.size()&&w.at(stop+1).isLetterOrNumber()):true;
   if(stop>0&&cleanTrail){
    QString piece;bool wd=false;
    if(extractPiece(QStringView(w).left(stop),false,true,piece,wd)&&acc.size()+piece.size()==target){
     if(validIban(acc+piece,target)){acc+=piece;matched.append(k);return 1;}
     return -1;
    }
   }
   if(!wholeWord)return -1;
   QString piece;bool wd=false;
   if(!extractPiece(QStringView(w),atChunkEnd,false,piece,wd))return -1;
   if(acc.size()+piece.size()>=target)return -1;
   acc+=piece;matched.append(k);endedWithDash=wd;
  }
  return 0;
 };

 for(int w=0;w<plain.size();++w){
  if(used.contains(w))continue;
  const auto& word=plain.at(w);
  const int li=wordLine.at(w);
  const int lineFrom=lines.at(li).from,lineTo=lines.at(li).to;
  for(qsizetype p=0;p+1<word.size();++p){
   if(p>0&&word.at(p-1).isLetterOrNumber())continue;
   if(p>=2&&isDash(word.at(p-1))&&word.at(p-2).isLetterOrNumber())continue;
   const int target=countryLength(word.at(p),word.at(p+1));
   if(target==0)continue;
   // Case 1: single-word IBAN starting at p.
   qsizetype stop=p;
   while(stop<word.size()){
    const QChar c=word.at(stop);
    if(isIbanChar(c))++stop;
    else if(isDash(c)&&stop>p&&stop+1<word.size()&&isIbanChar(word.at(stop+1)))++stop;
    else break;
   }
   const bool cleanTrail=stop==word.size()||(!word.at(stop).isLetterOrNumber()&&!(isDash(word.at(stop))&&stop+1<word.size()&&word.at(stop+1).isLetterOrNumber()));
   if(cleanTrail){
    QString single;bool wd=false;
    if(extractPiece(QStringView(word).mid(p,stop-p),false,true,single,wd)&&single.size()==target&&validIban(single,target)){
     out.append(QList<int>{w});used.insert(w);break;
    }
   }
   // Case 2: multi-word IBAN starting at p and reaching the end of word w.
   const bool atChunkEnd=(w+1==lineTo)||columnGap(plain,candidates,w+1)||isBorder(plain.at(w+1));
   const bool trailingWrapDash=atChunkEnd&&stop>p&&stop+1==word.size()&&isDash(word.at(stop));
   if(stop!=word.size()&&!trailingWrapDash)continue;
   QString acc;bool endedWithDash=false;
   if(!extractPiece(QStringView(word).mid(p),atChunkEnd,false,acc,endedWithDash)||acc.size()>=target)continue;
   if(acc.size()<4){
    // Only allow a 2-letter country code split from check digits across a tight sub-space OCR gap.
    if(acc.size()!=2||endedWithDash||w+1>=lineTo)continue;
    const auto& a=candidates.at(w).rect;const auto& b=candidates.at(w+1).rect;
    if(b.left()<a.left()||(b.left()-a.right()-1)*4>qMax(a.height(),b.height()))continue;
   }
   QList<int> matched{w};
   int status=0;
   if(w+1<lineTo&&!columnGap(plain,candidates,w+1)&&!isBorder(plain.at(w+1))){
    status=consumeLine(li,w+1,target,acc,matched,endedWithDash);
    if(status==1){
     out.append(matched);for(const int idx:matched)used.insert(idx);break;
    }
   }
   // Try wrapping once onto the next visual line within the same column chunk.
   if(status==0&&acc.size()>=4&&acc.size()<target&&li+1<lines.size()){
    const int lastOn0=matched.last();
    const bool endsChunk=(lastOn0+1==lineTo)||columnGap(plain,candidates,lastOn0+1)||isBorder(plain.at(lastOn0+1));
    if(!endsChunk)continue;
    QRect r0;int totalW=0,totalChars=0;
    for(const int idx:matched){r0|=candidates.at(idx).rect;totalW+=candidates.at(idx).rect.width();totalChars+=int(plain.at(idx).size());}
    const auto& nextLine=lines.at(li+1);
    const int h=qMax(r0.height(),nextLine.height);
    if(nextLine.top<=r0.top()||nextLine.top-r0.bottom()>int(1.8*h)+2)continue;
    int chunkFirst=w;
    while(chunkFirst>lineFrom&&!columnGap(plain,candidates,chunkFirst)&&!isBorder(plain.at(chunkFirst-1)))--chunkFirst;
    const int chunkLeft=candidates.at(chunkFirst).rect.left();
    const int chunkRight=r0.right();
    const double glyph=qMax(double(h)*0.5,double(totalW)/qMax(1,totalChars));
    bool foundWrap=false;
    for(int c=nextLine.from;c<nextLine.to;++c){
     if(c>nextLine.from&&!columnGap(plain,candidates,c)&&!isBorder(plain.at(c-1)))continue;
     const int cLeft=candidates.at(c).rect.left();
     if(cLeft<chunkLeft-int(2.5*glyph)-4||cLeft>chunkRight)continue;
     QString acc2=acc;QList<int> matched2=matched;bool dash2=false;
     if(consumeLine(li+1,c,target,acc2,matched2,dash2)==1){
      out.append(matched2);for(const int idx:matched2)used.insert(idx);foundWrap=true;break;
     }
    }
    if(foundWrap)break;
   }
  }
 }
 return out;
}
// #2076: a UPS tracking number is 1Z and 16 characters; recognition reads its "1Z" as "12", and one in ten
// of those 18-digit runs passes Luhn (128505239413052898). No card is numbered 12 with 18 digits. Only
// the card kind's own check leaves it out: a card label still takes it (cardValid), and the key rule's
// card check (otherMatch) keeps the plain test.
bool upsTracking(const QString& m) {QString d;for(const auto c:m)if(c.isDigit())d+=c;return d.size()==18&&d.startsWith(QLatin1String("12"));}
// #3028: small type can read a digit twice (6011 00009 9013 9424). A number grouped as a card, but with a digit too many
// that is the same as the one beside it, is one when the number without it is a card's. It has to start as a payment card
// does (3 to 6, or 22 to 27), and rows of round numbers or years (2000 2500 3000 35000) are none.
bool cardWithADigitTwice(const QString& m) {
 // At most 16 digits and three separators without it: a digit twice in a tail (5744 7621 6827 5217 66) makes no card.
 if(m.size()>20)return false;
 static const QRegularExpression issued(QStringLiteral("^(?:[3-6]|2[2-7])"));
 for(qsizetype i=1;i<m.size();++i){
  if(!m.at(i).isDigit()||m.at(i)!=m.at(i-1))continue;
  const auto once=m.first(i)+m.sliced(i+1);
  if(cardShaped(once)&&cardNumber(once)&&issued.match(once).hasMatch()&&!countedRow(once))return true;
 }
 return false;
}
// 0: as read; 1: digits; 2: hex; 3: email.
const QList<Rule>& rules() {
 static const QList<Rule> list{
  // #1942: a local part may hold any letter (josé, zoë). No address starts right after another "@"
  // (a fediverse handle, @me@mastodon.social), ends in a systemd unit's or an image file's suffix
  // (user@1000.service, icon@2x.png), or goes on with ":" and a path (git@github.com:org/repo.git;
  // a port, @db.internal:5432/app, still ends one, and so does a word, jane@example.com:urgent).
  // The last label ends the domain, so a shorter domain is never taken (user@foo.bar.service).
  {"email",QRegularExpression(R"((?:(?<![\p{L}\p{M}\p{N}_.%+@-])|(?<=^_|[\s|\x{2014}(<"'\x{201c}]_|^__|[\s|\x{2014}(<"'\x{201c}]__))[\p{L}\p{N}][\p{L}\p{M}\p{N}._%+-]*@[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?(?:\.[A-Za-z0-9](?:[A-Za-z0-9-]*[A-Za-z0-9])?)*\.(?!(?i:service|socket|mount|automount|timer|slice|scope|device|swap|path|png|jpe?g|gif|svg|webp|ico|bmp|tiff?|avif|heic)(?![\w-]))[A-Za-z]{2,}(?![\w-]|\.[A-Za-z0-9]|:(?!\d+/)[\w.~+-]*(?:/|\.git(?![\w-]))))"),{},3},
  // #1939: a card number is grouped as a card is printed and is no counted row, except after a card
  // label (findOrdered). A diff's sign may start its word before three digits or more
  // (-5493-9997-9808-2174, -411 11111 1111 1111, {+4111...); a country code (+82 10-...) starts none.
  {"card",QRegularExpression(R"((?:(?<![\d-])|(?<=(?<![^\s{])[-+])(?=\d{3}))(?<!\d\.)\d(?:[ -]?\d){12,18}(?!\d))"),[](const QString& m){return ((cardNumber(m)&&cardGrouping(m))||cardWithADigitTwice(m))&&!countedRow(m)&&!timestamp(m)&&!compactTimestamp(m)&&!upsTracking(m);},1},
  // #1939: a package version shaped as an address is none: after an epoch (1:8.17.4.28) or before a
  // release (8.17.4.28-3.fc45, 2.11.7.54-1ubuntu2). A range (10.0.0.1-10.0.0.255) stays. Each
  // lookbehind has a fixed length: Qt 6.4's PCRE2 rejects variable-length ones.
  {"ip",QRegularExpression(R"((?<![\d.vV])(?<!(?<![\w:.])\d:)(?<!(?<![\w:.])\d\d:)(?:(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)\.){3}(?:25[0-5]|2[0-4]\d|1\d\d|[1-9]?\d)(?:/\d{1,2}|:\d{1,5})?(?!\d|\.\d|-\d+[.~+]?[A-Za-z]))"),validIpv4,1},
  // #2851: a label may be read into the address after it (Contact:2001:db8::42).
  {"ip",QRegularExpression(R"((?:(?<![\w:])|(?<=[G-Zg-z]:)(?=[23][0-9A-Fa-f]{3}:|[Ff][CcDd][0-9A-Fa-f]{2}:|[Ff][Ee]80:))(?:[0-9A-Fa-f]{0,4}:){2,7}[0-9A-Fa-f]{0,4}(?![\w:]))"),validIpv6,2},
  // #1939: nor after a currency sign (an order number after "#" is left out in findOrdered). An area
  // code may end at a slash, as in German (+49 30 / 813854, 030 / 813854).
  // #1975: nor a number of digits right after "~" (about, or a Wikipedia temporary account,
  // ~2026-61798-25); a "+" dialling form after it stays one (Sol S10 on #1976).
  // #2851: a list's bullet read into the number (-020 7946 0958) starts it only before a "+", a trunk 0
  // or a whole 3-3-4 number.
  {"phone",QRegularExpression(R"((?<![\w+.$€£¥₹])(?:(?<!-)|(?<=(?<![^\s])-)(?=\+\d|0\d|\(?\d{3}\)?[ .-]\d{3}[ .-]\d{4}(?!\d)))(?!(?<=~)\d)(?<!(?<![A-Za-z0-9])\d\d:)(?:\+\d{1,3}[ .-]?(?:\d{1,5} ?/ ?)?|0\d{2,4} ?/ ?)?(?:\(\d{1,4}\)[ .-]?)?\d{1,4}(?:[ .-]?\d{2,4}){1,5}(?![\w-]|\.\d|:\d\d))"),[](const QString& m){
    // At least 7 digits and at most 15 (E.164); a date or an IPv4 address is not a number to call.
    static const QRegularExpression date(R"(^(?:\d{4}[-./]\d{1,2}[-./]\d{1,2}|\d{1,2}[-./]\d{1,2}[-./]\d{2,4})$)"),dotted(R"(^\d{1,3}(?:\.\d{1,3}){3}$)");
    // Separated by dots alone, a number is a phone in the 3-3-4 grouping or in
    // pairs (01.23.45.67.89); 26.1112.4660 is a version.
    static const QRegularExpression dots(R"(^\d+(?:\.\d+)+$)"),grouped(R"(^(?:\d{3}\.\d{3}\.\d{4}|\d{2}(?:\.\d{2}){3,})$)");
    if(dots.match(m).hasMatch()&&!grouped.match(m).hasMatch())return false;
    // #1975: a span of years is no number to call (1995-2026, (1952-2001)).
    // Years 1900 to 2099 only: Korea's eight-digit service numbers start 15xx to 18xx (1899-1995; Sol S9 on #1976).
    {static const QRegularExpression years(R"(^\(?((?:19|20)\d\d) ?[-–] ?((?:19|20)\d\d)\)?$)");
     const auto y=years.match(m);if(y.hasMatch()&&y.captured(2).toInt()>=y.captured(1).toInt())return false;}
    // More than ten digits unbroken is written only after a "+" (16-446655440000 was a UUID's tail).
    // #1939: except an 11-digit mobile written whole, as China (138...) and the trunk-0 countries (UK
    // 07700..., Japan 090..., Korea 010...) write them.
    static const QRegularExpression longGroup(R"(\d{11,})"),mobile(R"(^(?:1[3-9]\d{9}|0[1-9]\d{9})$)");
    if(!m.startsWith('+')&&longGroup.match(m).hasMatch()&&!mobile.match(m).hasMatch())return false;
    if(cardShaped(m))return false;
    // #1895: an ISBN-13 is no number to call, nor is a date with the hour after it (2026-11-22 14,
    // cut at the time's colon). A ZIP+4 code is left out where its line says so (findOrdered).
    // #1939: nor a date with a dashed time after it (Screenshot From 2026-11-22 14-03-59.png), nor a
    // counted row (calendar days, year headers).
    static const QRegularExpression dated(R"(^\d{4}-\d{1,2}-\d{1,2}(?:[ T_]\d{1,2}(?:[-.]\d{2}){0,2})?$)");
    // A number with its international "+" and a country code of one to three digits is a number to call
    // whatever its groups (+44 20 21 22 23 24); a diff's added year row (+2023 2024 2025) is none.
    static const QRegularExpression dialled(R"(^\+\d{1,3}(?!\d))");
    if(isbn13(m)||dated.match(m).hasMatch()||(!dialled.match(m).hasMatch()&&countedRow(m)))return false;
    // #1939: nor an EAN-13 as printed under its bar code (9 602850 531546), three colour channels
    // (rgb 247 177 121) or a count with spaces between its thousands (1 912 615).
    static const QRegularExpression ean(R"(^\d \d{6} \d{6}$)"),thousands(R"(^\d{1,2}(?: \d{3}){2,3}$)");
    if(ean.match(m).hasMatch()||thousands.match(m).hasMatch())return false;
    {const auto groups=numberGroups(m);
     if(!m.startsWith('+')&&!m.contains('(')&&groups.size()==3&&std::all_of(groups.cbegin(),groups.cend(),[](QStringView g){return g.size()<=3&&g.toInt()<=255;}))return false;}
    const int count=digits(m);return count>=7&&count<=15&&!date.match(m).hasMatch()&&!dotted.match(m).hasMatch();},1},
 };
 return list;
}
// #2134: a rule's name in a false-alarm report: its kind, and for addresses which form.
QString ruleName(const Rule& rule){
 if(rule.category=="ip")return rule.view==2?QStringLiteral("ip.v6"):QStringLiteral("ip.v4");
 return rule.category;
}
// #1856: words that hold a card number or an address of their own, read as the
// card and email rules read them (an address's lost dot restored, #1840).
bool otherMatch(const QList<int>& words,const QList<QString>& plain,const QList<RecognizedWord>& candidates,QSet<int>* cards) {
 QList<QString> asRead,numbers;QList<RecognizedWord> boxes;
 for(const int w:words){asRead.append(plain.at(w));numbers.append(digitView(plain.at(w)));boxes.append(candidates.at(w));}
 const auto email=emailView(asRead,boxes,false);
 bool found=false;
 // Cards first, so every card's words are collected before an address answers.
 for(const auto* kind:{"card","email"})for(const auto& rule:rules()){
  if(rule.category!=QLatin1String(kind))continue;
  // #1942: without the gap joins, which guess at an address: a key's next line ("A91de" "@b3fa.aFe")
  // must not read as an address and stop the key's cover (Sol on #1956).
  const auto joined=join(rule.view==1?numbers:email,boxes,false,rule.category,{},false);
  for(auto it=rule.pattern.globalMatch(joined.text);it.hasNext();){
   const auto m=it.next();
   // #1939: the key rule keeps the card check it had (the earlier card rule), not the grouping and
   // counted-row checks the card kind adds.
   if(rule.category=="card"){if(!cardNumber(m.captured()))continue;}
   else if(rule.valid&&!rule.valid(m.captured()))continue;
   found=true;if(!cards||rule.category!="card")return true;
   for(const int i:owners(joined,m.capturedStart(),m.capturedLength()))cards->insert(words.at(i));
  }
 }
 return found;
}
}
QStringList categories() {return {"email","phone","ip","card","key","name","list"};}
QStringList keyShapes() {return {putgd::strings::editor::quick_redact::aws_access_key_ids(),putgd::strings::editor::quick_redact::github_tokens_ghp_gho_ghu(),putgd::strings::editor::quick_redact::gitlab_tokens_glpat_the_other(),putgd::strings::editor::quick_redact::slack_tokens_xox_xapp(),putgd::strings::editor::quick_redact::stripe_secret_keys_sk_rk(),putgd::strings::editor::quick_redact::openai_anthropic_google_hugging_face(),putgd::strings::editor::quick_redact::passwords_in_connection_strings_postgres(),putgd::strings::editor::quick_redact::values_of_secret_named_settings(),putgd::strings::editor::quick_redact::slack_discord_teams_zapier_google(),putgd::strings::editor::quick_redact::json_web_tokens(),putgd::strings::editor::quick_redact::pem_key_blocks(),putgd::strings::editor::quick_redact::unbroken_hex_base64_runs_of(),
 putgd::strings::editor::quick_redact::discord_bot_tokens_age_secret(),putgd::strings::editor::quick_redact::passwords_in_command_line_flags(),
 putgd::strings::editor::quick_redact::values_beside_below_a_password(),putgd::strings::editor::quick_redact::n2fa_setup_keys_recovery_codes(),
 putgd::strings::editor::quick_redact::qr_codes_holding_a_2fa()};}
bool luhn(const QString& number) {
 int sum=0;bool twice=false;int count=0;
 for(auto it=number.crbegin();it!=number.crend();++it){
  if(!it->isDigit())continue;int d=it->digitValue();++count;
  if(twice){d*=2;if(d>9)d-=9;}sum+=d;twice=!twice;
 }
 return count>0&&sum%10==0;
}
namespace {
QList<Match> findOrdered(const QList<RecognizedWord>& candidates,const QStringList& chosen,bool spellingLinesOut);
// #1618, decision 3: name and list terms. Literal text, never a regex: an
// entry's parts (split at spaces, - _ . and lower-to-upper changes between its
// letters and digits; punctuation before the first or after the last stays
// part of the entry) must appear in order, joined by nothing or by one space
// or word gap, one of - _ . and one space or word gap, each optional, starting
// and ending at a word edge or beside a character that is not a letter or
// digit. Both sides are compared after NFKC, full case folding, one apostrophe
// and, on Latin, Greek and Cyrillic letters, accent stripping; a term of 6
// letters or more also folds the usual recognition confusions. Lengths count
// code points.
bool stripsMarks(QChar::Script script) {return script==QChar::Script_Latin||script==QChar::Script_Greek||script==QChar::Script_Cyrillic;}
QString literalView(const QString& word) {
 QList<char32_t> kept;QChar::Script base=QChar::Script_Unknown;
 for(const auto c:normalized(word).normalized(QString::NormalizationForm_KD).toUcs4()){
  const auto category=QChar::category(char32_t(c));
  const bool mark=category==QChar::Mark_NonSpacing||category==QChar::Mark_SpacingCombining||category==QChar::Mark_Enclosing;
  // Accents go only where the script uses them as accents; elsewhere (Indic
  // vowel signs, say) a mark is a letter of its own.
  if(mark){if(stripsMarks(base))continue;}else base=QChar::script(char32_t(c));
  kept.append(c==0x2019||c==0x2018||c==0x02bc||c==0x201b||c==0x2032||c==0xff07?char32_t('\''):char32_t(c));
 }
 // Default case folding, which keeps kır and kir apart, plus the one full
 // folding expansion Qt's one-to-one folding lacks after NFKC: ß and ẞ to ss.
 auto folded=QString::fromUcs4(kept.constData(),kept.size()).normalized(QString::NormalizationForm_C).toCaseFolded();
 folded.replace(QChar(0x00df),QStringLiteral("ss"));folded.replace(QChar(0x1e9e),QStringLiteral("ss"));
 return folded;
}
char32_t pointAt(const QString& text,qsizetype i) {
 const auto c=text.at(i);
 if(c.isHighSurrogate()&&i+1<text.size()&&text.at(i+1).isLowSurrogate())return QChar::surrogateToUcs4(c,text.at(i+1));
 return c.unicode();
}
bool insidePair(const QString& text,qsizetype i) {return i>0&&i<text.size()&&text.at(i).isLowSurrogate()&&text.at(i-1).isHighSurrogate();}
qsizetype points(const QString& text) {qsizetype n=0;for(qsizetype i=0;i<text.size();++i)if(!insidePair(text,i))++n;return n;}
qsizetype letters(const QString& text) {qsizetype n=0;for(const auto c:text.toUcs4())if(QChar::isLetter(char32_t(c)))++n;return n;}
// I, l, 1 and | read as one character, as do O and 0 (case is already folded).
QChar confusion(QChar c) {return c=='i'||c=='l'||c=='1'||c=='|'?QChar('l'):c=='o'||c=='0'?QChar('o'):c;}
QStringList termParts(const QString& term) {
 const auto text=normalized(term).trimmed();
 qsizetype first=-1,last=-1;
 for(qsizetype i=0;i<text.size();++i)if(!insidePair(text,i)&&QChar::isLetterOrNumber(pointAt(text,i))){if(first<0)first=i;last=i;}
 // Nothing to find without a letter or digit (the validator refuses it).
 if(first<0)return {};
 if(text.at(last).isHighSurrogate())++last;
 QStringList parts;QString current;
 // By code point, so a lower-to-upper change outside the BMP (Deseret 𐐨𐐁) splits too.
 char32_t previous=0;
 for(qsizetype i=first;i<=last;){
  const auto c=pointAt(text,i);const qsizetype width=c>0xffff?2:1;
  if(QChar::isSpace(c)||c=='-'||c=='_'||c=='.'){if(!current.isEmpty())parts.append(current);current.clear();previous=c;i+=width;continue;}
  if(QChar::isUpper(c)&&QChar::isLower(previous)&&!current.isEmpty()){parts.append(current);current.clear();}
  current+=text.mid(i,width);previous=c;i+=width;
 }
 if(!current.isEmpty())parts.append(current);
 // Punctuation before the first letter or after the last stays literal: an
 // entry ".env" is not "env". Whitespace there is a join like any other, so
 // "# 42" is the parts "#" and "42" and matches "# 42" and "#42".
 // One whitespace test everywhere, Qt's (as the validator trims): U+0085 too.
 const auto chunks=[](const QString& edge){QStringList out{QString()};for(const auto c:edge){if(c.isSpace())out.append(QString());else out.last()+=c;}return out;};
 auto lead=chunks(text.left(first)),trail=chunks(text.mid(last+1));
 parts.first().prepend(lead.takeLast());parts.last().append(trail.takeFirst());
 lead.removeAll(QString());trail.removeAll(QString());
 parts=lead+parts+trail;
 for(auto& part:parts)part=literalView(part);
 parts.removeAll(QString());
 return parts;
}
// One spelling to look for: its parts, whether the join before each part
// after the first is a comma ("Hudson, Patrick"), and whether up to four digits
// may follow (usernames often end in digits).
struct Form {QStringList parts;QList<bool> comma;bool digits=false;bool fold=false;qsizetype weight=0;};
Form form(QStringList parts,bool digits=false,QList<bool> comma={}) {
 Form out;out.parts=std::move(parts);out.digits=digits;
 while(out.comma.size()+1<out.parts.size())out.comma.append(comma.value(out.comma.size(),false));
 qsizetype count=0;for(const auto& part:std::as_const(out.parts)){out.weight+=points(part);count+=letters(part);}
 out.fold=count>=6;
 return out;
}
bool real(const Joined& joined,qsizetype i) {return i>=0&&i<joined.text.size()&&joined.owner.at(i)>=0;}
// Whether the code point starting at `i`, or ending just before `i`, is a
// recognized letter or digit, or a mark that belongs to one (an Indic vowel
// sign is part of its word).
bool wordPoint(char32_t c) {return QChar::isLetterOrNumber(c)||QChar::isMark(c);}
bool wordCharacterAt(const Joined& joined,qsizetype i) {return real(joined,i)&&wordPoint(pointAt(joined.text,i));}
bool wordCharacterBefore(const Joined& joined,qsizetype i) {
 if(!real(joined,i-1))return false;
 return wordPoint(insidePair(joined.text,i-1)?pointAt(joined.text,i-2):pointAt(joined.text,i-1));
}
// Where a part starting at `at` can end: the comparison, with `rn` and `m`
// read for each other when folding.
void partEnds(const Joined& joined,qsizetype at,const QString& part,qsizetype k,bool fold,QList<qsizetype>& out) {
 if(k==part.size()){out.append(at);return;}
 if(!real(joined,at))return;
 const auto c=joined.text.at(at);
 if(fold){
  if(part.at(k)=='m'&&c=='r'&&real(joined,at+1)&&joined.text.at(at+1)=='n')partEnds(joined,at+2,part,k+1,fold,out);
  if(c=='m'&&k+1<part.size()&&part.at(k)=='r'&&part.at(k+1)=='n')partEnds(joined,at+1,part,k+2,fold,out);
  if(confusion(c)==confusion(part.at(k)))partEnds(joined,at+1,part,k+1,fold,out);
 }else if(c==part.at(k))partEnds(joined,at+1,part,k+1,fold,out);
}
// Where the next part may start after a join at `at` (decision 3): nothing, up
// to two characters from space - _ . (a word gap counts as a space), or a
// space, one of - _ . and a space ("Patrick - Hudson"). With `comma`, a comma
// with an optional space either side ("Hudson, Patrick"). So "patrick__hudson"
// joins and "Patrick -- Hudson" (four characters) does not. Each offset comes
// once.
QList<qsizetype> joinEnds(const Joined& joined,qsizetype at,bool comma) {
 const auto space=[&](qsizetype i){return i<joined.text.size()&&joined.text.at(i)==' ';};
 const auto mark=[&](qsizetype i){return real(joined,i)&&QStringLiteral("-_.").contains(joined.text.at(i));};
 const auto joiner=[&](qsizetype i){return space(i)||mark(i);};
 QList<qsizetype> out;
 const auto add=[&](qsizetype i){if(!out.contains(i))out.append(i);};
 if(comma){
  const auto p=space(at)?at+1:at;
  if(real(joined,p)&&joined.text.at(p)==','){add(p+1);if(space(p+1))add(p+2);}
  return out;
 }
 add(at);
 if(joiner(at)){add(at+1);if(joiner(at+1))add(at+2);}
 if(space(at)&&mark(at+1)&&space(at+2))add(at+3);
 return out;
}
// The longest end of `form` starting at `at`, or -1. Each (part, offset) is
// worked out once, so a long term with a near miss stays linear in its joins.
qsizetype formEnd(const Joined& joined,qsizetype at,const Form& form,int part,QHash<quint64,qsizetype>& seen) {
 const auto key=(quint64(part)<<40)|quint64(at);
 if(const auto it=seen.constFind(key);it!=seen.cend())return it.value();
 QList<qsizetype> ends;partEnds(joined,at,form.parts.at(part),0,form.fold,ends);
 qsizetype best=-1;
 for(const auto end:std::as_const(ends)){
  if(part+1<form.parts.size()){for(const auto next:joinEnds(joined,end,form.comma.at(part)))best=qMax(best,formEnd(joined,next,form,part+1,seen));continue;}
  auto stop=end;
  if(form.digits)for(int d=0;d<4&&real(joined,stop)&&joined.text.at(stop).isDigit();++d)++stop;
  // A term ends at a word edge or beside a character that is not a letter or digit.
  if(!wordCharacterAt(joined,stop)||!wordCharacterBefore(joined,stop))best=qMax(best,stop);
 }
 seen.insert(key,best);
 return best;
}
// Every occurrence, overlapping ones too: claim() keeps a word in one match.
QList<QList<int>> formHits(const Joined& joined,const Form& form) {
 QList<QList<int>> out;
 if(form.parts.isEmpty())return out;
 for(qsizetype at=0;at<joined.text.size();++at){
  if(insidePair(joined.text,at)||!real(joined,at)||(wordCharacterBefore(joined,at)&&wordCharacterAt(joined,at)))continue;
  QHash<quint64,qsizetype> seen;const auto end=formEnd(joined,at,form,0,seen);
  if(end>at)out.append(owners(joined,at,end-at));
 }
 return out;
}
// #1942: the login as a prompt word is compared: case folded, with I, l, 1 and | read
// as one character and O and 0 as another; logins of 3 characters or more.
QString promptLogin(const QString& login) {
 QString out;for(const auto c:literalView(login))out+=confusion(c);
 return points(out)>=3?out:QString();
}
bool promptHolds(const QString& word,const QString& login) {
 static const QRegularExpression prompt(QStringLiteral("^\\S{0,2}?(\\S+?)[A-Za-z0-9][A-Za-z0-9.-]*:[~/]\\S*$"));
 if(!prompt.match(word).hasMatch())return false;
 QString folded;for(const auto c:word)folded+=confusion(c);
 // Up to two glyphs of a window edge or caret before it, read as | l I 1 j ! ( or [ (folded to l).
 static const QString edge=QStringLiteral("lj!([");
 qsizetype from=0;
 while(from<2&&from<folded.size()&&!folded.mid(from).startsWith(login)&&edge.contains(folded.at(from)))++from;
 if(!folded.mid(from).startsWith(login))return false;
 // An "@" recognition kept before the host's colon names the login: it must follow it at once (Sol on #1956: with login
 // alice, malice@host and alicedev@host are other logins).
 const auto at=folded.indexOf('@');
 if(at>=0&&at<folded.indexOf(':'))return at==from+login.size();
 // The login, then the host: at least one more character before the colon.
 return from+login.size()<folded.indexOf(':');
}
// Decision 3's name forms: the whole name, "last, first" (first name only),
// first initial plus last name, the login (with the part rules, so jane.doe
// is also jane-doe), and each part of 3 characters or more on its own. A form
// of one part needs 3 characters too. The login and initial-plus-last forms may
// end in up to four digits.
QList<Form> nameForms(const QString& login,const QString& realName) {
 QList<Form> out;
 const auto add=[&](Form f){if(!f.parts.isEmpty()&&(f.parts.size()>1||points(f.parts.first())>=3))out.append(std::move(f));};
 QStringList words{QString()};for(const auto c:normalized(realName)){if(c.isSpace())words.append(QString());else words.last()+=c;}
 words.removeAll(QString());
 if(!words.isEmpty()){
  add(form(termParts(realName)));
  if(words.size()>=2){
   const auto last=termParts(words.last()),first=termParts(words.first());
   if(!last.isEmpty()&&!first.isEmpty()){
    QList<bool> comma(last.size()-1,false);comma.append(true);
    add(form(last+first,false,comma));
    // A first name of one letter is its own initial: the whole name covers it.
    // The first character, whole: a letter outside the BMP is two UTF-16 units.
    const auto initial=first.first().left(first.first().at(0).isHighSurrogate()&&first.first().size()>1?2:1);
    if(letters(first.join(QString()))>=2&&!initial.isEmpty()&&QChar::isLetter(pointAt(initial,0))&&points(last.join(QString()))>=3)add(form(QStringList{initial}+last,true));
   }
  }
  for(const auto& word:words)for(const auto& part:termParts(word))if(points(part)>=3)add(form({part}));
 }
 add(form(termParts(login),true));
 // Longest first, so a whole name is one match rather than one per part.
 std::stable_sort(out.begin(),out.end(),[](const Form& a,const Form& b){return a.weight>b.weight;});
 return out;
}
// A hit keeps the words no earlier match claimed, as for keys: dropping it
// would leave a name bare because a neighbour took one of its words.
void claim(const QString& category,QList<int> words,QSet<int>& taken,QList<Match>& matches,const QString& rule={},QSet<int>* spannedKey=nullptr) {
 if(spannedKey&&!spannedKey->isEmpty()){
  // #3779: if a name/list match touches a word only partially covered by a key span, promote that word
  // to whole-word coverage so the other private text in the same word is never left readable.
  for(int w:words){
   if(!spannedKey->contains(w))continue;
   for(auto& m:matches)if(m.words.contains(w))m.spans.erase(std::remove_if(m.spans.begin(),m.spans.end(),[&](const WordSpan& s){return s.word==w;}),m.spans.end());
   spannedKey->remove(w);taken.insert(w);
  }
 }
 words.erase(std::remove_if(words.begin(),words.end(),[&](int w){return taken.contains(w);}),words.end());
 if(words.isEmpty())return;
 std::sort(words.begin(),words.end());words.erase(std::unique(words.begin(),words.end()),words.end());
 for(const int w:words)taken.insert(w);
 matches.append({category,words,rule.isEmpty()?category:rule});
}
// Decision 6: the subjects a pattern sees (QuickRedact.h): every line, then
// every pair of consecutive lines in reading order, joined with "\n". A pair's
// hit counts only when it crosses that break, so a hit inside one line is
// claimed once, from the line, and pairs inside a line come out as they do in
// the line alone. A lone surrogate becomes U+FFFD (it can match nothing either
// way).
// `gaps`: where a line has the gaps of split names closed (closedSubjects), and the labels on either side.
struct Gap {qsizetype at=0;bool leads=false,dotted=false;QString before,after;};
struct Subject {Joined text;qsizetype lineBreak=-1;QList<Gap> gaps={};};
QList<Subject> patternSubjects(const QList<QString>& plain,const QList<RecognizedWord>& candidates) {
 QList<Joined> lines;
 for(int i=0;i<plain.size();++i){
  if(i==0||candidates.at(i).line!=candidates.at(i-1).line)lines.append(Joined{});
  else{lines.last().text+=' ';lines.last().owner.append(-1);}
  auto word=plain.at(i);
  for(qsizetype k=0;k<word.size();++k){
   const bool paired=(word.at(k).isHighSurrogate()&&k+1<word.size()&&word.at(k+1).isLowSurrogate())||(word.at(k).isLowSurrogate()&&k>0&&word.at(k-1).isHighSurrogate());
   if(word.at(k).isSurrogate()&&!paired)word[k]=QChar(QChar::ReplacementCharacter);
  }
  lines.last().text+=word;for(qsizetype k=0;k<word.size();++k)lines.last().owner.append(i);
 }
 QList<Subject> out;
 for(const auto& line:std::as_const(lines))out.append({line});
 for(qsizetype k=0;k+1<lines.size();++k){
  Subject pair{lines.at(k),lines.at(k).text.size()};
  pair.text.text+='\n';pair.text.owner.append(-1);pair.text.text+=lines.at(k+1).text;pair.text.owner+=lines.at(k+1).owner;
  out.append(pair);
 }
 return out;
}
// #2941: recognition can split a dotted name beside one of its dots ("node17.corp. invalid", "files .wayne.example").
// Measured with PP-OCRv6 in 11 fonts, 11 to 24 px, such a gap is at most 0.29 line heights wide; a real space is wider
// in a monospaced font, but can be as narrow in a proportional one. A small letter or a digit has to follow the dot, so
// the end of a sentence ("Done. Next") is no such gap. Tesseract's are wider (up to half a line height), so two words whose
// letters are equally wide, as in a monospaced font, may stand up to 0.7 of a letter apart: a space there takes one letter
// or more. Whether word i follows word i - 1 over one.
bool splitName(const QList<RecognizedWord>& candidates,int i) {
 if(i<=0||i>=candidates.size()||candidates.at(i).line!=candidates.at(i-1).line)return false;
 const auto& left=candidates.at(i-1).text;const auto& right=candidates.at(i).text;const auto& a=candidates.at(i-1).rect;const auto& b=candidates.at(i).rect;
 if(left.isEmpty()||right.isEmpty()||b.left()<a.left())return false;
 const int gap=b.left()-(a.right()+1),height=qMax(a.height(),b.height());
 const double one=double(a.width())/left.size(),other=double(b.width())/right.size();
 const bool even=left.size()>=3&&right.size()>=3&&qMin(one,other)>=0.93*qMax(one,other)&&gap<=0.7*qMin(one,other)&&gap<=0.5*height;
 if(gap>0.32*height&&!even)return false;
 const auto starts=[](QChar c){return c.isLower()||c.isDigit();};
 if(left.back()=='.')return left.size()>1&&left.at(left.size()-2).isLetterOrNumber()&&starts(right.front());
 return right.front()=='.'&&left.back().isLetterOrNumber()&&right.size()>1&&starts(right.at(1));
}
bool label(QChar c) {return c.isLetterOrNumber()||c=='_'||c=='-';}
// What a pattern sees besides the text as shown: each line that has such gaps, with them closed. Only a hit that crosses
// one counts (crossesGaps). A gap is `dotted` where the text beside it is a longer name already:
//  - two labels before it ("node17.corp.", not "e.g."), not both numbers ("Python 3.12. then") unless one follows;
//  - ".wayne.example" after it, or three labels ("lab.example.org"): a sentence can end before a name of two
//    ("Install it. put.gd starts");
//  - or, for a name split at two dots ("node17. corp .invalid"), where the next gap is one.
// Labels are walked by hand: an unanchored expression that has to end at the gap is quadratic in a long word.
QList<Subject> closedSubjects(const QList<Subject>& shown,const QList<RecognizedWord>& candidates) {
 const auto number=[](QStringView v){return std::all_of(v.begin(),v.end(),[](QChar c){return c.isDigit();});};
 QList<Subject> out;
 for(const auto& subject:shown){
  if(subject.lineBreak>=0)continue;
  Subject closed;const auto& line=subject.text;auto& gaps=closed.gaps;const auto& t=closed.text.text;
  for(qsizetype k=0;k<line.text.size();++k){
   if(line.owner.at(k)<0&&k+1<line.text.size()&&splitName(candidates,line.owner.at(k+1))){gaps.append({closed.text.text.size(),line.text.at(k+1)=='.'});continue;}
   closed.text.text+=line.text.at(k);closed.text.owner.append(line.owner.at(k));
  }
  for(qsizetype n=gaps.size()-1;n>=0;--n){
   auto& gap=gaps[n];
   // A sentence can end at the gap before this one, but not where a dot leads ("node17 .corp. invalid").
   const qsizetype low=!gap.leads&&n>0&&!gaps.at(n-1).leads?gaps.at(n-1).at:0;
   const auto back=[&](qsizetype end){auto i=end;while(i>low&&label(t.at(i-1)))--i;return i;};
   const auto forward=[&](qsizetype from){auto i=from;while(i<t.size()&&label(t.at(i)))++i;return i;};
   const auto end=gap.at-(gap.leads?0:1),start=back(end);gap.before=t.mid(start,end-start);
   const auto from=gap.at+(gap.leads?1:0);auto to=forward(from);gap.after=t.mid(from,to-from);
   if(start-1>low&&t.at(start-1)=='.'){
    const auto first=back(start-1);const QStringView above=QStringView(t).mid(first,start-1-first);
    // One letter after a dotted name starts a sentence ("Get put.gd. a new way"), not a label.
    gap.dotted=!gap.before.isEmpty()&&!above.isEmpty()&&(gap.before.size()>1||above.size()>1)&&gap.after.size()>1&&(!number(gap.before)||!number(above)||number(gap.after));
   }
   if(!gap.dotted&&n+1<gaps.size()&&gaps.at(n+1).at==to)gap.dotted=gaps.at(n+1).leads&&gaps.at(n+1).dotted;
   for(int more=gap.leads?1:2;!gap.dotted&&more>0&&to+1<t.size()&&t.at(to)=='.'&&label(t.at(to+1));--more){to=forward(to+1);gap.dotted=more==1;}
  }
  if(!gaps.isEmpty())out.append(closed);
 }
 return out;
}
// #3230: what a pattern sees besides the text as shown and its closed gaps, since it is typed for the text as it is and one
// misread character hides that. Only a hit that holds a changed character counts (the breaks in find()).
// dots: which line has its dots put back, or -1 for digits.
struct Repaired {Subject subject;QList<qsizetype> changed;qsizetype dots=-1;};
// Each line with the letters beside a digit that recognition often reads for one put back: l and I as 1, O as 0.
// "nodel17.corp" for "node17.corp" is found as "node117.corp".
QList<Repaired> digitSubjects(const QList<Subject>& shown) {
 QList<Repaired> out;
 for(const auto& subject:shown){
  if(subject.lineBreak>=0)continue;
  Repaired line{subject,{}};auto& t=line.subject.text.text;const auto& read=subject.text.text;
  const auto digit=[&](qsizetype i){return i>=0&&i<read.size()&&read.at(i)>='0'&&read.at(i)<='9';};
  const auto one=[&](qsizetype i){return read.at(i)=='l'||read.at(i)=='I';};
  for(qsizetype i=0;i<read.size();){
   const auto c=read.at(i);auto end=i+1;
   if(one(i))while(end<read.size()&&one(end))++end;
   const bool before=digit(i-1),after=digit(end);
   if((one(i)||c=='O')&&(before||after))for(;i<end;++i){t[i]=c=='O'?'0':'1';line.changed.append(i);}
   i=end;
  }
  if(!line.changed.isEmpty())out.append(line);
 }
 return out;
}
// The words a pattern itself holds ("printer" and "lan" in \bprinter\.lan\b), case folded: whole runs of letters, digits,
// "-" and "_", not the letters of its syntax ([[:lower:]], (?<domain>…), \p{Lu}) or of what it must not match ((?!…)).
// places: where each of them stands in the pattern, in order.
struct PatternWord {QString word;qsizetype start,end;};
QSet<QString> patternWords(const QString& pattern,QList<PatternWord>* places=nullptr) {
 QSet<QString> out;QString run;const auto n=pattern.size();qsizetype i=0,start=0;
 const auto flush=[&]{if(run.size()>1){out.insert(run.toCaseFolded());if(places)places->append({run.toCaseFolded(),start,i});}run.clear();};
 const auto past=[&](qsizetype i,QChar c){const auto at=pattern.indexOf(c,i);return at<0?n:at+1;};
 // Past the class that opens at i.
 const auto afterClass=[&](qsizetype i){
  ++i;if(i<n&&pattern.at(i)=='^')++i;if(i<n&&pattern.at(i)==']')++i;
  while(i<n&&pattern.at(i)!=']'){
   if(pattern.at(i)=='\\')i+=2;
   else if(pattern.at(i)=='['&&i+1<n&&pattern.at(i+1)==':'){const auto end=pattern.indexOf(QLatin1String(":]"),i);i=end<0?i+1:end+2;}
   else ++i;
  }
  return qMin(n,i+1);
 };
 int denied=0,depth=0;
 while(i<n){
  const auto c=pattern.at(i),next=i+1<n?pattern.at(i+1):QChar();if(run.isEmpty())start=i;
  if(c=='\\'){
   if(next=='-'||next=='_'){run+=next;i+=2;continue;}
   flush();i+=2;
   if(QStringLiteral("pPxgkNo").contains(next)&&i<n&&pattern.at(i)=='{')i=past(i,'}');
   else if(next=='k'&&i<n&&pattern.at(i)=='<')i=past(i,'>');
   continue;
  }
  if(label(c)){if(denied==0)run+=c;++i;continue;}
  flush();
  if(c=='['){i=afterClass(i);continue;}
  if(c=='{'){const auto end=pattern.indexOf('}',i);i=end<0?i+1:end+1;continue;}
  if(c==')'){if(depth>0&&depth--==denied)denied=0;++i;continue;}
  if(c!='('){++i;continue;}
  ++depth;++i;
  if(next=='*'){while(i<n&&pattern.at(i)!=')')++i;continue;}
  if(next!='?')continue;
  const auto kind=QStringView(pattern).mid(i+1,2);
  if(kind.startsWith('!')||kind==QLatin1String("<!")){if(denied==0)denied=depth;i+=2;}
  else if(kind.startsWith('=')||kind==QLatin1String("<="))i+=2;
  else if(kind.startsWith('<')||kind==QLatin1String("P<"))i=past(i,'>');
  else if(kind.startsWith('\''))i=past(i+2,'\'');
  else {++i;while(i<n&&(pattern.at(i).isLetter()||pattern.at(i)=='-'||pattern.at(i)=='^'))++i;}
 }
 flush();
 return out;
}
// Whether a hit in a closed line goes across a gap, and each gap it goes across is one in a name: the text beside it is
// dotted already, or the pattern itself holds a label beside it ("printer\.lan"). So a pattern for any dotted name does
// not take the end of a sentence in small letters ("ok. thanks") for one.
bool crossesGaps(const Subject& subject,const PatternHit& hit,const QSet<QString>& words) {
 auto gap=std::upper_bound(subject.gaps.cbegin(),subject.gaps.cend(),hit.start,[](qsizetype at,const Gap& g){return at<g.at;});
 const auto end=hit.start+hit.length;
 if(gap==subject.gaps.cend()||gap->at>=end)return false;
 for(;gap!=subject.gaps.cend()&&gap->at<end;++gap)
  if(!gap->dotted&&!words.contains(gap->before.toCaseFolded())&&!words.contains(gap->after.toCaseFolded()))return false;
 return true;
}
// Where a pattern has a literal dot: pairs holds the words on both sides of one ("office" and "invalid" in office\.invalid,
// "corp" with each of the two in corp\.(?:invalid|test)), after the words right behind one.
struct PatternDots {QSet<std::pair<QString,QString>> pairs;QSet<QString> after;};
PatternDots patternDots(const QString& pattern) {
 static const QString dot=QStringLiteral("(?:\\\\\\.|\\[\\.\\])"),choice=QStringLiteral("(?:\\((?:\\?:)?(?:[\\p{L}\\p{N}_\\\\-]+\\|)*)?$");
 static const QRegularExpression between(QStringLiteral("^(?:(?:\\|[\\p{L}\\p{N}_\\\\|-]*)?\\))?")+dot+choice),behind(dot+QStringLiteral("(?:\\)[+*?]?)?")+choice);
 PatternDots out;QList<PatternWord> words;patternWords(pattern,&words);
 for(qsizetype w=0;w<words.size();++w){
  const auto& right=words.at(w);
  // A repeated or optional last letter ("tests?") makes it no whole word.
  if(right.end<pattern.size()&&QStringLiteral("?*+{").contains(pattern.at(right.end)))continue;
  if(!behind.match(pattern.left(right.start)).hasMatch())continue;
  out.after.insert(right.word);
  for(qsizetype l=0;l<w;++l)if(const auto& left=words.at(l);between.match(pattern.mid(left.end,right.start-left.end)).hasMatch())out.pairs.insert({left.word,right.word});
 }
 return out;
}
// Whether a dot at `at` is one the pattern has: between two words it has one between ("office invalid"), or between a label with
// a digit or a hyphen and such a pair ("web12 intra.test" for web[0-9]+\.intra\.test, but not "to corp.example" for
// [a-z0-9-]+\.corp\.example).
bool ownDot(const QString& text,qsizetype at,const PatternDots& own) {
 const auto endOf=[&](qsizetype from){while(from<text.size()&&label(text.at(from)))++from;return from;};
 auto from=at;while(from>0&&label(text.at(from-1)))--from;const auto end=endOf(at+1);
 const auto left=text.mid(from,at-from),right=text.mid(at+1,end-at-1).toCaseFolded();
 if(!own.after.contains(right))return false;
 if(own.pairs.contains({left.toCaseFolded(),right}))return true;
 return end<text.size()&&text.at(end)=='.'&&own.pairs.contains({right,text.mid(end+1,endOf(end+1)-end-1).toCaseFolded()})&&std::any_of(left.cbegin(),left.cend(),[](QChar c){return c=='-'||(c>='0'&&c<='9');});
}
// Each line with the spaces that may be a lost dot put back ("lab-3.office invalid"): where one pattern has a dot, and at
// most 0.6 line heights wide.
QList<Repaired> dottedSubjects(const QList<Subject>& shown,const QList<RecognizedWord>& candidates,const PatternDots& own) {
 QList<Repaired> out;if(own.pairs.isEmpty())return out;
 for(qsizetype at=0;at<shown.size();++at){
  const auto& subject=shown.at(at);
  if(subject.lineBreak>=0)continue;
  Repaired line{subject,{},at};auto& t=line.subject.text;
  // Twice, since a dot can stand beside one that is put back after it ("web34 intra test").
  for(int pass=0;pass<2;++pass)for(qsizetype k=1;k+1<t.text.size();++k){
   if(t.owner.at(k)>=0||t.owner.at(k-1)<0||t.owner.at(k+1)<0||t.text.at(k)=='.'||!t.text.at(k-1).isLetterOrNumber()||!t.text.at(k+1).isLetterOrNumber())continue;
   const auto& a=candidates.at(t.owner.at(k-1)).rect;const auto& b=candidates.at(t.owner.at(k+1)).rect;
   if(b.left()<a.left()||b.left()-(a.right()+1)>0.6*qMax(a.height(),b.height())||!ownDot(t.text,k,own))continue;
   t.text[k]='.';line.changed.append(k);
  }
  std::sort(line.changed.begin(),line.changed.end());
  if(!line.changed.isEmpty())out.append(line);
 }
 return out;
}
// Whether a hit holds a character put back, and each dot put back in it stands inside it and is one its own pattern has.
bool repairCounts(const Repaired& line,const PatternHit& hit,const PatternDots& own) {
 const auto end=hit.start+hit.length;auto at=std::lower_bound(line.changed.cbegin(),line.changed.cend(),hit.start);
 if(at==line.changed.cend()||*at>=end)return false;
 if(line.dots>=0)for(;at!=line.changed.cend()&&*at<end;++at)if(*at==hit.start||*at+1==end||!ownDot(line.subject.text.text,*at,own))return false;
 return true;
}
// The matches mapped back to the caller's word order, sorted by first word.
Result mapped(Result result,const QList<int>& original) {
 for(auto& match:result.matches){
  for(auto& word:match.words)word=original.at(word);
  for(auto& span:match.spans)span.word=original.at(span.word);
  std::sort(match.words.begin(),match.words.end());
 }
 std::sort(result.matches.begin(),result.matches.end(),[](const Match& a,const Match& b){return a.words.first()<b.words.first();});
 return result;
}
bool lowSurrogateAt(const QString& text,qsizetype i) {return i>0&&i<text.size()&&text.at(i).isLowSurrogate()&&text.at(i-1).isHighSurrogate();}
}
// PCRE2's own start-of-pattern limits come first: they can stop a search, never
// change a match, and stop the classic runaway shapes ((a+)+$) in about a
// millisecond, so the patterns after one still run. The time bound is the
// child's deadline kill (src/ui/QuickRedactRunner.h), not these.
void matchPatterns(const QStringList& subjects,const QStringList& patterns,const std::function<void(PatternOutcome)>& done,const Breaks& breaks) {
 static const QString limits=QStringLiteral("(*LIMIT_MATCH=10000)(*LIMIT_DEPTH=10000)");
 for(int p=0;p<patterns.size();++p){
  PatternOutcome outcome;outcome.pattern=p;
  const auto options=QRegularExpression::UseUnicodePropertiesOption;
  const QRegularExpression pattern(limits+patterns.at(p),options);
  // After an empty match, global matching tries for a longer one at the same
  // place (PCRE2_NOTEMPTY_ATSTART, anchored) before moving on, as
  // QRegularExpression::globalMatch does; its iterator cannot tell a stopped
  // search from the end, so the loop is written out.
  const QRegularExpression longer(limits+QStringLiteral("(*NOTEMPTY_ATSTART)")+patterns.at(p),options);
  bool finished=pattern.isValid()&&longer.isValid();
  for(int s=0;finished&&s<subjects.size();++s){
   // Made valid UTF-16 once (a lone surrogate becomes U+FFFD, the same length),
   // so no search has to check the whole subject again.
   auto text=subjects.at(s);
   for(qsizetype k=0;k<text.size();++k){
    const bool paired=(text.at(k).isHighSurrogate()&&k+1<text.size()&&text.at(k+1).isLowSurrogate())||(text.at(k).isLowSurrogate()&&k>0&&text.at(k-1).isHighSurrogate());
    if(text.at(k).isSurrogate()&&!paired)text[k]=QChar(QChar::ReplacementCharacter);
   }
   constexpr auto checked=QRegularExpression::DontCheckSubjectStringMatchOption;
   const auto offsets=breaks.value(s);
   // Global iteration as Qt's: the next start is the previous match's end;
   // after an empty match, a non-empty one is tried at the same place
   // (anchored, PCRE2_NOTEMPTY_ATSTART), else the start moves one whole code
   // point. Every start, retries included, is first moved off the second half
   // of a surrogate pair (\C and \K can leave a match there), and an empty
   // match is never reported.
   const auto whole=[&](qsizetype i){return lowSurrogateAt(text,i)?i+1:i;};
   const auto nextPoint=[&](qsizetype i){return i+(i+1<text.size()&&text.at(i).isHighSurrogate()&&text.at(i+1).isLowSurrogate()?2:1);};
   for(qsizetype at=0;(at=whole(at))<=text.size();){
    auto found=pattern.match(text,at,QRegularExpression::NormalMatch,checked);
    if(!found.isValid()){finished=false;break;}
    if(!found.hasMatch())break;
    if(found.capturedLength()==0){
     const auto empty=whole(found.capturedStart());
     if(empty>text.size())break;
     const auto retry=longer.match(text,empty,QRegularExpression::NormalMatch,QRegularExpression::AnchorAtOffsetMatchOption|checked);
     if(!retry.isValid()){finished=false;break;}
     // An empty retry (\K can make one) counts as none: move on.
     if(!retry.hasMatch()||retry.capturedLength()==0){at=nextPoint(empty);continue;}
     found=retry;
    }
    // A hit in a pair or a closed line counts only where it reaches a break
    // (QuickRedact.h); the rest are left out here, so they never count toward
    // a caller's cap.
    const auto first=offsets.isEmpty()?offsets.cend():std::lower_bound(offsets.cbegin(),offsets.cend(),found.capturedStart());
    if(offsets.isEmpty()||(first!=offsets.cend()&&*first<found.capturedEnd()))outcome.hits.append({s,found.capturedStart(),found.capturedLength()});
    at=found.capturedEnd();
   }
  }
  outcome.finished=finished;
  if(!finished)outcome.hits.clear();
  if(done)done(std::move(outcome));
 }
}
QList<Match> find(const QList<RecognizedWord>& candidates,const QStringList& chosen) {return find(candidates,chosen,{},0).matches;}
QString withheldText(const QString& kind) {
 return kind==QLatin1String("otp")?putgd::strings::editor::quick_redact::n2fa_qr_code_withheld():kind==QLatin1String("wifi")?putgd::strings::editor::quick_redact::wi_fi_qr_code_withheld():putgd::strings::editor::quick_redact::qr_code_with_a_key();
}
QJsonArray withholdSecretCodes(QJsonArray codes) {
 for(qsizetype i=0;i<codes.size();++i){
  auto code=codes.at(i).toObject();
  if(!code.value(QLatin1String("text")).isString())continue;
  const auto kind=codeSecret(code.value(QLatin1String("text")).toString());
  if(kind.isEmpty())continue;
  code.remove(QLatin1String("text"));code[QLatin1String("kind")]=QStringLiteral("withheld");code[QLatin1String("withheld")]=kind;
  codes[i]=code;
 }
 return codes;
}
namespace {
QList<RecognizedWord> codeWords(const QString& text) {
 QList<RecognizedWord> words;int line=0;
 QString normalized=text;normalized.replace(QLatin1String("\r\n"),QLatin1String("\n"));normalized.replace('\r','\n');
 for(const auto& row:normalized.split('\n')){
  int x=0;
  for(const auto& word:row.split(QRegularExpression(QStringLiteral("[ \t]+")),Qt::SkipEmptyParts)){
   words.append({word,QRect(x,line*30,int(word.size())*8,20),100,line});
   x+=int(word.size())*8+8;
  }
  ++line;
 }
 return words;
}
// Semicolon-delimited K:value; fields with \ escaping ; , : and \ (WIFI:, MECARD:).
QList<QPair<QString,QString>> parseTaggedFields(QStringView body) {
 QList<QPair<QString,QString>> fields;QString field;bool escaped=false;
 const auto flush=[&]{
  const auto at=field.indexOf(':');
  if(at>0)fields.append({field.left(at).toUpper(),field.mid(at+1)});
  field.clear();
 };
 for(const auto c:body){
  if(escaped){field+=c;escaped=false;continue;}
  if(c=='\\'){escaped=true;continue;}
  if(c==';'){flush();continue;}
  field+=c;
 }
 flush();
 return fields;
}
bool ibanShape(QString value) {
 value.remove(' ');value.remove('\t');
 static const QRegularExpression pattern(QStringLiteral("^[A-Za-z]{2}\\d{2}[A-Za-z0-9]{11,30}$"));
 return pattern.match(value).hasMatch();
}
// SEPA EPC QR / GiroCode (EPC069-12): BCD / 001|002 / 1..8 / SCT|INST / BIC / Name / IBAN.
bool isSepaPayment(const QString& text) {
 QString norm=text;norm.replace(QLatin1String("\r\n"),QLatin1String("\n"));norm.replace('\r','\n');
 const QStringList lines=norm.split('\n');
 if(lines.size()<7||lines.at(0)!=QLatin1String("BCD")||(lines.at(1)!=QLatin1String("001")&&lines.at(1)!=QLatin1String("002"))
    ||lines.at(2).size()!=1||lines.at(2).at(0)<'1'||lines.at(2).at(0)>'8'
    ||(lines.at(3)!=QLatin1String("SCT")&&lines.at(3)!=QLatin1String("INST")))return false;
 static const QRegularExpression bic(QStringLiteral("^[A-Za-z]{6}[A-Za-z0-9]{2}(?:[A-Za-z0-9]{3})?$"));
 const QString lineBic=lines.at(4).trimmed();
 return (lineBic.isEmpty()||bic.match(lineBic).hasMatch())&&!lines.at(5).trimmed().isEmpty()&&ibanShape(lines.at(6).trimmed());
}
// For explicitly tagged contact email fields (vCard EMAIL, MECARD EMAIL, mailto:).
bool hasContactEmail(QString value) {
 value=value.trimmed();
 if(value.startsWith(QLatin1String("mailto:"),Qt::CaseInsensitive))value=value.mid(7).trimmed();
 if(!value.contains('@'))return false;
 for(const auto& part:value.split(QRegularExpression(QStringLiteral("[,;]+")),Qt::SkipEmptyParts))
  if(!find(codeWords(part.trimmed()),{QStringLiteral("email")}).isEmpty())return true;
 return false;
}
// For explicitly tagged phone fields (vCard TEL, MECARD TEL, tel:, explicit ?phone=).
bool hasContactPhone(QString value,int minDigits=5) {
 value=value.trimmed();
 if(value.startsWith(QLatin1String("tel:"),Qt::CaseInsensitive))value=value.mid(4).trimmed();
 // RFC 3966 parameters (;ext=..., ;phone-context=...) follow the dialled number.
 if(const auto semi=value.indexOf(';');semi>=0)value=value.left(semi).trimmed();
 // Optional trailing extension (x123, ext. 123).
 static const QRegularExpression ext(QStringLiteral("(?:\\s*(?:ext\\.?|x)\\s*\\d+)$"),QRegularExpression::CaseInsensitiveOption);
 value.remove(ext);
 int count=0;
 for(const auto c:value){
  if(c>='0'&&c<='9')++count;
  else if(!QStringLiteral("+-(). /").contains(c))return false;
 }
 return count>=minDigits&&count<=15;
}
QString unescapeVCard(QString value) {
 QString out;out.reserve(value.size());
 for(qsizetype i=0;i<value.size();++i){
  if(value.at(i)=='\\'&&i+1<value.size()){
   const QChar next=value.at(++i);
   if(next=='n'||next=='N')out+='\n';
   else out+=next;
  }else out+=value.at(i);
 }
 return out;
}
// Highest-specificity category present in `matches` (key > email > card > ip > phone > name > list).
QString bestMatchCategory(const QList<Match>& matches) {
 static const QStringList order{QStringLiteral("key"),QStringLiteral("email"),QStringLiteral("card"),QStringLiteral("ip"),QStringLiteral("phone"),QStringLiteral("name"),QStringLiteral("list")};
 int best=int(order.size());
 for(const auto& m:matches){const int rank=int(order.indexOf(m.category));if(rank>=0&&rank<best)best=rank;}
 return best<order.size()?order.at(best):QString();
}
// Extracts the text lines of a decoded code that Quick redact's rules should see for each category,
// plus explicit contact/payment signals. Structural metadata (vCard REV/UID, VEVENT timestamps,
// open Wi-Fi fields, URL path IDs) is kept out of rules that would over-cover it.
struct CodeView {
 bool payment=false;
 bool contactEmail=false;
 bool contactPhone=false;
 bool allowEmailText=true;
 bool allowCardText=true;
 bool allowIpText=true;
 bool allowPhoneText=true;
 QStringList generalLines; // text for email/card/ip/name/list (and phone when allowPhoneText)
 QStringList phoneLines;   // optional narrower text for phone (e.g. vCard without URL field)
 QStringList ipLines;      // optional narrower text for ip (e.g. HTTP(S) URL host only)
};
CodeView inspectCode(const QString& trimmed) {
 CodeView view;
 // 1. Wi-Fi QR: password case is already handled by codeSecret() under `key`.
 // Open Wi-Fi (or when `key` isn't chosen): only SSID/fields for name/list, never email/phone/card/ip.
 if(trimmed.startsWith(QLatin1String("WIFI:"),Qt::CaseInsensitive)){
  view.allowEmailText=view.allowCardText=view.allowIpText=view.allowPhoneText=false;
  for(const auto& [k,v]:parseTaggedFields(QStringView(trimmed).mid(5)))if(k==QLatin1String("S")&&!v.isEmpty())view.generalLines.append(v);
  return view;
 }
 // 2. 2FA enrolment URI when `key` was not chosen: check label (path) for email/name/list only.
 if(trimmed.startsWith(QLatin1String("otpauth://"),Qt::CaseInsensitive)||trimmed.startsWith(QLatin1String("otpauth-migration://"),Qt::CaseInsensitive)){
  view.allowCardText=view.allowIpText=view.allowPhoneText=false;
  const QUrl url(trimmed);
  const QString path=QUrl::fromPercentEncoding(url.path().toUtf8());
  if(!path.isEmpty())view.generalLines.append(path);
  const QUrlQuery query(url);
  for(const auto& [k,v]:query.queryItems(QUrl::FullyDecoded))if(k.compare(QLatin1String("issuer"),Qt::CaseInsensitive)==0&&!v.isEmpty())view.generalLines.append(v);
  return view;
 }
 // 3. SEPA EPC / GiroCode payment QR code.
 if(isSepaPayment(trimmed)){
  view.payment=true;
  view.allowCardText=view.allowIpText=view.allowPhoneText=false;
  QString norm=trimmed;norm.replace(QLatin1String("\r\n"),QLatin1String("\n"));norm.replace('\r','\n');
  const QStringList lines=norm.split('\n');
  // Skip the fixed header lines (BCD/002/1/SCT); keep BIC, beneficiary name, IBAN and remittance for name/list/email.
  for(qsizetype i=4;i<lines.size();++i)if(!lines.at(i).trimmed().isEmpty())view.generalLines.append(lines.at(i).trimmed());
  return view;
 }
 // 4. vCard (BEGIN:VCARD ... END:VCARD).
 if(trimmed.startsWith(QLatin1String("BEGIN:VCARD"),Qt::CaseInsensitive)){
  QString unfolded=trimmed;
  unfolded.replace(QLatin1String("\r\n "),QString());unfolded.replace(QLatin1String("\r\n\t"),QString());
  unfolded.replace(QLatin1String("\n "),QString());unfolded.replace(QLatin1String("\n\t"),QString());
  unfolded.replace(QLatin1String("\r\n"),QLatin1String("\n"));unfolded.replace('\r','\n');
  static const QSet<QString> structural{QStringLiteral("BEGIN"),QStringLiteral("END"),QStringLiteral("VERSION"),QStringLiteral("REV"),QStringLiteral("UID"),QStringLiteral("PRODID"),QStringLiteral("PHOTO"),QStringLiteral("LOGO"),QStringLiteral("SOUND"),QStringLiteral("TZ"),QStringLiteral("GEO"),QStringLiteral("CLASS"),QStringLiteral("SORT-STRING"),QStringLiteral("X-ABUID"),QStringLiteral("KEY")};
  for(const auto& rawLine:unfolded.split('\n')){
   const auto colon=rawLine.indexOf(':');if(colon<=0)continue;
   QString prop=rawLine.left(colon).section(';',0,0);
   if(const auto dot=prop.indexOf('.');dot>=0)prop=prop.mid(dot+1);
   prop=prop.trimmed().toUpper();
   if(structural.contains(prop))continue;
   QString val=unescapeVCard(rawLine.mid(colon+1).trimmed());
   if(val.isEmpty())continue;
   if(prop==QLatin1String("EMAIL")){if(hasContactEmail(val))view.contactEmail=true;}
   else if(prop==QLatin1String("TEL")){if(hasContactPhone(val))view.contactPhone=true;}
   if(prop==QLatin1String("N")||prop==QLatin1String("ADR"))val.replace(';',QLatin1Char(' '));
   view.generalLines.append(val);
   if(prop!=QLatin1String("URL"))view.phoneLines.append(val);
  }
  return view;
 }
 // 5. MECARD:
 if(trimmed.startsWith(QLatin1String("MECARD:"),Qt::CaseInsensitive)){
  for(const auto& [k,rawVal]:parseTaggedFields(QStringView(trimmed).mid(7))){
   QString val=rawVal.trimmed();if(val.isEmpty())continue;
   if(k==QLatin1String("EMAIL")){if(hasContactEmail(val))view.contactEmail=true;}
   else if(k==QLatin1String("TEL")||k==QLatin1String("TEL-AV")){if(hasContactPhone(val))view.contactPhone=true;}
   if(k==QLatin1String("N"))val.replace(',',QLatin1Char(' '));
   view.generalLines.append(val);
   if(k!=QLatin1String("URL"))view.phoneLines.append(val);
  }
  return view;
 }
 // 6. Contact URI schemes: mailto:, tel:.
 if(trimmed.startsWith(QLatin1String("mailto:"),Qt::CaseInsensitive)){
  const QString body=trimmed.mid(7);
  const auto q=body.indexOf('?');
  const QString recipients=QUrl::fromPercentEncoding((q>=0?body.left(q):body).toUtf8());
  if(hasContactEmail(recipients))view.contactEmail=true;
  if(!recipients.isEmpty())view.generalLines.append(recipients);
  if(q>=0){
   const QUrlQuery query(body.mid(q+1));
   for(const auto& [k,v]:query.queryItems(QUrl::FullyDecoded)){
    const QString low=k.toLower();
    if((low==QLatin1String("to")||low==QLatin1String("cc")||low==QLatin1String("bcc"))&&hasContactEmail(v))view.contactEmail=true;
    if(!v.trimmed().isEmpty())view.generalLines.append(v);
   }
  }
  view.phoneLines=view.generalLines;
  return view;
 }
 if(trimmed.startsWith(QLatin1String("tel:"),Qt::CaseInsensitive)){
  const QString target=QUrl::fromPercentEncoding(trimmed.mid(4).section('?',0,0).toUtf8());
  if(hasContactPhone(target))view.contactPhone=true;
  view.allowEmailText=view.allowCardText=view.allowIpText=view.allowPhoneText=false;
  view.generalLines.append(target);
  return view;
 }
 // 7. Calendar events (BEGIN:VEVENT / BEGIN:VCALENDAR): strip structural metadata and timestamps.
 if(trimmed.startsWith(QLatin1String("BEGIN:VEVENT"),Qt::CaseInsensitive)||trimmed.startsWith(QLatin1String("BEGIN:VCALENDAR"),Qt::CaseInsensitive)){
  QString unfolded=trimmed;
  unfolded.replace(QLatin1String("\r\n "),QString());unfolded.replace(QLatin1String("\r\n\t"),QString());
  unfolded.replace(QLatin1String("\n "),QString());unfolded.replace(QLatin1String("\n\t"),QString());
  unfolded.replace(QLatin1String("\r\n"),QLatin1String("\n"));unfolded.replace('\r','\n');
  static const QSet<QString> skip{QStringLiteral("BEGIN"),QStringLiteral("END"),QStringLiteral("VERSION"),QStringLiteral("PRODID"),QStringLiteral("CALSCALE"),QStringLiteral("METHOD"),QStringLiteral("UID"),QStringLiteral("DTSTAMP"),QStringLiteral("DTSTART"),QStringLiteral("DTEND"),QStringLiteral("CREATED"),QStringLiteral("LAST-MODIFIED"),QStringLiteral("SEQUENCE"),QStringLiteral("STATUS"),QStringLiteral("TRANSP"),QStringLiteral("RRULE"),QStringLiteral("EXDATE"),QStringLiteral("RECURRENCE-ID"),QStringLiteral("TZID"),QStringLiteral("TZOFFSETFROM"),QStringLiteral("TZOFFSETTO"),QStringLiteral("GEO")};
  for(const auto& rawLine:unfolded.split('\n')){
   const auto colon=rawLine.indexOf(':');if(colon<=0)continue;
   const QString prop=rawLine.left(colon).section(';',0,0).trimmed().toUpper();
   if(skip.contains(prop))continue;
   const QString val=unescapeVCard(rawLine.mid(colon+1).trimmed());
   if(val.isEmpty())continue;
   if((prop==QLatin1String("ORGANIZER")||prop==QLatin1String("ATTENDEE"))&&hasContactEmail(val))view.contactEmail=true;
   view.generalLines.append(val);
   if(prop!=QLatin1String("URL"))view.phoneLines.append(val);
  }
  return view;
 }
 // 8. Ordinary HTTP(S) web links: never false-positive on path/query numeric IDs or version paths.
 if((trimmed.startsWith(QLatin1String("http://"),Qt::CaseInsensitive)||trimmed.startsWith(QLatin1String("https://"),Qt::CaseInsensitive))
    &&!trimmed.contains('\n')&&!trimmed.contains('\r')&&!trimmed.contains(' ')&&!trimmed.contains('\t')){
  const QUrl url(trimmed);
  view.allowPhoneText=false;
  view.allowIpText=!url.host().isEmpty();
  if(!url.host().isEmpty())view.ipLines.append(url.host());
  // Check WhatsApp direct phone links (wa.me/<digits>) and explicit phone query parameters (?phone=..., ?tel=...).
  if(url.host().compare(QLatin1String("wa.me"),Qt::CaseInsensitive)==0){
   const QString path=url.path().mid(1).section('/',0,0);
   if(hasContactPhone(path,7))view.contactPhone=true;
  }
  const QUrlQuery query(url);
  QStringList emailParts;
  if(!url.userInfo().isEmpty())emailParts.append(QUrl::fromPercentEncoding(url.userInfo().toUtf8()));
  const QString decodedPath=QUrl::fromPercentEncoding(url.path().toUtf8());
  if(decodedPath.contains('@'))emailParts.append(decodedPath);
  for(const auto& [k,v]:query.queryItems(QUrl::FullyDecoded)){
   if(namesPhone(k)&&hasContactPhone(v,7))view.contactPhone=true;
   if(v.contains('@'))emailParts.append(v);
  }
  if(!emailParts.isEmpty()&&!find(codeWords(emailParts.join('\n')),{QStringLiteral("email")}).isEmpty())view.contactEmail=true;
  view.allowEmailText=false;
  view.allowCardText=false;
  view.generalLines.append(QUrl::fromPercentEncoding(trimmed.toUtf8()));
  return view;
 }
 // 9. Generic plain-text QR code.
 view.generalLines.append(trimmed);
 view.phoneLines=view.generalLines;
 return view;
}
}
QString codeSecret(const QString& content) {
 const auto text=content.trimmed();
 if(text.startsWith(QLatin1String("otpauth://"),Qt::CaseInsensitive)||text.startsWith(QLatin1String("otpauth-migration://"),Qt::CaseInsensitive))return QStringLiteral("otp");
 if(text.startsWith(QLatin1String("WIFI:"),Qt::CaseInsensitive)){
  // Any password field with a value counts, whatever T says or a later empty P: readers take the first
  // value they find (Sol on #1952).
  for(const auto& [k,v]:parseTaggedFields(QStringView(text).mid(5)))if(k==QLatin1String("P")&&!v.isEmpty())return QStringLiteral("wifi");
 }
 // Anything else Keys and tokens finds in it, read as recognized lines of words.
 QList<RecognizedWord> words;int line=0;
 for(const auto& row:text.split('\n')){
  int x=0;
  for(const auto& word:row.split(QRegularExpression(QStringLiteral("[ \t\r]+")),Qt::SkipEmptyParts)){words.append({word,QRect(x,line*30,int(word.size())*8,20),100,line});x+=int(word.size())*8+8;}
  ++line;
 }
 return find(words,{QStringLiteral("key")}).isEmpty()?QString():QStringLiteral("key");
}
Result matchCodes(const QStringList& contents,const QStringList& chosen,const Sources& sources,int budgetMs,const std::atomic_bool* cancel,const PatternMatcher& matcher) {
 Result out;
 if(contents.isEmpty()||chosen.isEmpty())return out;
 QElapsedTimer clock;clock.start();
 const bool wantKey=chosen.contains(QStringLiteral("key"));
 const bool wantEmail=chosen.contains(QStringLiteral("email"));
 const bool wantCard=chosen.contains(QStringLiteral("card"));
 const bool wantIp=chosen.contains(QStringLiteral("ip"));
 const bool wantPhone=chosen.contains(QStringLiteral("phone"));
 const bool wantName=chosen.contains(QStringLiteral("name"));
 const bool wantList=chosen.contains(QStringLiteral("list"));
 QStringList nameTermCats;
 if(wantName)nameTermCats.append(QStringLiteral("name"));
 if(wantList&&!sources.terms.isEmpty())nameTermCats.append(QStringLiteral("list"));
 Sources termOnly=sources;termOnly.patterns.clear();
 // Phase 1: check built-in categories, name and list terms in specificity order (key > email > card > ip > phone > name > list).
 // Unmatched codes that still need list regex patterns are collected for a single shared PatternMatcher call below.
 struct PatternCode {int codeIndex;QStringList lines;};
 QList<PatternCode> pendingPatterns;
 for(int i=0;i<contents.size();++i){
  if(cancel&&cancel->load()){out.unfinished=true;return out;}
  const QString trimmed=contents.at(i).trimmed();
  if(trimmed.isEmpty())continue;
  if(wantKey){
   if(const auto secret=codeSecret(trimmed);!secret.isEmpty()){out.codeMatches.append({i,QStringLiteral("key"),secret});continue;}
  }
  const CodeView view=inspectCode(trimmed);
  if(wantCard&&view.payment){out.codeMatches.append({i,QStringLiteral("card"),QStringLiteral("payment")});continue;}
  const QString generalText=view.generalLines.join('\n');
  const QList<RecognizedWord> generalWords=generalText.isEmpty()?QList<RecognizedWord>{}:codeWords(generalText);
  if(wantEmail&&(view.contactEmail||(view.allowEmailText&&!generalWords.isEmpty()&&!find(generalWords,{QStringLiteral("email")}).isEmpty()))){
   out.codeMatches.append({i,QStringLiteral("email"),QStringLiteral("email")});continue;
  }
  if(wantCard&&view.allowCardText&&!generalWords.isEmpty()&&!find(generalWords,{QStringLiteral("card")}).isEmpty()){
   out.codeMatches.append({i,QStringLiteral("card"),QStringLiteral("card")});continue;
  }
  if(wantIp&&view.allowIpText){
   const QList<RecognizedWord>& ipWords=view.ipLines.isEmpty()?generalWords:codeWords(view.ipLines.join('\n'));
   if(!ipWords.isEmpty()&&!find(ipWords,{QStringLiteral("ip")}).isEmpty()){out.codeMatches.append({i,QStringLiteral("ip"),QStringLiteral("ip")});continue;}
  }
  if(wantPhone){
   if(view.contactPhone){out.codeMatches.append({i,QStringLiteral("phone"),QStringLiteral("phone")});continue;}
   if(view.allowPhoneText){
    const QList<RecognizedWord> phoneWords=view.phoneLines.isEmpty()?QList<RecognizedWord>{}:codeWords(view.phoneLines.join('\n'));
    if(!phoneWords.isEmpty()&&!find(phoneWords,{QStringLiteral("phone")}).isEmpty()){out.codeMatches.append({i,QStringLiteral("phone"),QStringLiteral("phone")});continue;}
   }
  }
  if(!nameTermCats.isEmpty()&&!generalWords.isEmpty()){
   const auto found=find(generalWords,nameTermCats,termOnly,0);
   if(const auto best=bestMatchCategory(found.matches);!best.isEmpty()){out.codeMatches.append({i,best,best});continue;}
  }
  if(wantList&&!sources.patterns.isEmpty()&&!view.generalLines.isEmpty())pendingPatterns.append({i,view.generalLines});
 }
 // Phase 2: list regex patterns across all still-unmatched codes in one PatternMatcher call.
 if(wantList&&!sources.patterns.isEmpty()&&!pendingPatterns.isEmpty()){
  if(budgetMs<=0){
   for(int p=0;p<sources.patterns.size();++p)out.skippedPatterns.append(p);
   return out;
  }
  QStringList subjects;Breaks breaks;QList<int> ownerCode;
  for(const auto& item:std::as_const(pendingPatterns)){
   QStringList lines;
   for(const auto& block:item.lines){
    QString norm=block;norm.replace(QLatin1String("\r\n"),QLatin1String("\n"));norm.replace('\r','\n');
    for(const auto& line:norm.split('\n'))if(!line.trimmed().isEmpty())lines.append(line.trimmed());
   }
   for(const auto& line:std::as_const(lines)){subjects.append(line);breaks.append(QList<qsizetype>{});ownerCode.append(item.codeIndex);}
   for(qsizetype k=0;k+1<lines.size();++k){subjects.append(lines.at(k)+'\n'+lines.at(k+1));breaks.append(QList<qsizetype>{lines.at(k).size()});ownerCode.append(item.codeIndex);}
  }
  if(!subjects.isEmpty()){
   QSet<int> finished,matchedCodes;
   const auto take=[&](const PatternOutcome& outcome){
    if(!outcome.finished||outcome.pattern<0||outcome.pattern>=sources.patterns.size())return;
    finished.insert(outcome.pattern);
    for(const auto& hit:outcome.hits)if(hit.subject>=0&&hit.subject<ownerCode.size())matchedCodes.insert(ownerCode.at(hit.subject));
   };
   if(matcher){
    for(const auto& outcome:matcher(subjects,breaks,sources.patterns))take(outcome);
   }else{
    for(int p=0;p<sources.patterns.size();++p){
     if(cancel&&cancel->load()){out.unfinished=true;break;}
     if(clock.elapsed()>=budgetMs)break;
     matchPatterns(subjects,{sources.patterns.at(p)},[&](PatternOutcome outcome){outcome.pattern=p;take(outcome);},breaks);
    }
   }
   for(int p=0;p<sources.patterns.size();++p)if(!finished.contains(p))out.skippedPatterns.append(p);
   for(const auto& item:std::as_const(pendingPatterns))if(matchedCodes.contains(item.codeIndex))out.codeMatches.append({item.codeIndex,QStringLiteral("list"),QStringLiteral("list")});
  }
 }
 return out;
}
Result find(const QList<RecognizedWord>& candidates,const QStringList& chosen,const Sources& sources,int budgetMs) {return find(candidates,chosen,sources,budgetMs,{});}
namespace {
// #1911: the second read's word boxes, and whether one of them overlaps a
// first-read word on its row (the second word's height holds its centre, and
// their columns meet), which the second read then replaces.
QList<QRect> secondBoxes(const QList<RecognizedWord>& candidates){
 QList<QRect> out;for(const auto& w:candidates)if(w.second)out.append(w.rect);
 return out;
}
bool overlappedBySecond(const QRect& own,const QList<QRect>& seconds){
 const auto centre=own.center().y();
 return std::any_of(seconds.cbegin(),seconds.cend(),[&](const QRect& r){return centre>=r.top()&&centre<=r.bottom()&&r.left()<=own.right()&&r.right()>=own.left();});
}
// The words a match was found among: the first read alone, or for a match
// holding a second-read word, the page with the second read in place. Asked
// only of the words on a match's rows, so a dense page stays cheap.
struct MatchView {
 QList<QRect> seconds;bool second=false;
 MatchView(const QList<RecognizedWord>& candidates,const Match& match):seconds(secondBoxes(candidates)),
  second(std::any_of(match.words.cbegin(),match.words.cend(),[&](int w){return w>=0&&w<candidates.size()&&candidates.at(w).second;})){}
 bool sees(const RecognizedWord& word)const{
  if(seconds.isEmpty())return true;
  return second?(word.second||!overlappedBySecond(word.rect,seconds)):!word.second;
 }
};
}
namespace {
// Recognition may give one visual line as two layout blocks, so the end of a
// line arrives after the lines below it. Matching runs over lines as they
// appear: words grouped by the height of their centres (within half the
// median word height) and ordered left to right; the matches are mapped back.
Result findRead(const QList<RecognizedWord>& candidates,const QStringList& chosen,const Sources& sources,int budgetMs,const std::function<void(const Result&)>& progress,const std::atomic_bool* cancel,const PatternMatcher& matcher) {
 QElapsedTimer clock;clock.start();
 const auto cancelled=[cancel]{return cancel&&cancel->load(std::memory_order_relaxed);};
 QList<int> order(candidates.size());std::iota(order.begin(),order.end(),0);
 QList<int> heights;for(const auto& word:candidates)heights.append(word.rect.height());std::sort(heights.begin(),heights.end());
 const double tolerance=qMax(2.0,heights.isEmpty()?2.0:heights.at(heights.size()/2)*0.5);
 std::stable_sort(order.begin(),order.end(),[&](int a,int b){return candidates.at(a).rect.center().y()<candidates.at(b).rect.center().y();});
 QList<QList<int>> rows;double centre=0;
 for(const int i:order){
  const double y=candidates.at(i).rect.center().y();
  if(rows.isEmpty()||std::abs(y-centre)>tolerance){rows.append(QList<int>{i});centre=y;}
  else{rows.last().append(i);centre+=(y-centre)/rows.last().size();}
 }
 QList<RecognizedWord> ordered;QList<int> original;
 for(int r=0;r<rows.size();++r){
  auto row=rows.at(r);std::stable_sort(row.begin(),row.end(),[&](int a,int b){return candidates.at(a).rect.left()<candidates.at(b).rect.left();});
  for(const int i:row){auto word=candidates.at(i);word.line=r;ordered.append(word);original.append(i);}
 }
 Result result;
 result.matches=findOrdered(ordered,chosen,sources.spellingLinesOut);
 // #1618: name, then list, after the five kinds; a word belongs to one match.
 const bool name=chosen.contains("name"),list=chosen.contains("list");
 const int patternCount=list?int(sources.patterns.size()):0;
 const auto skipRest=[&](int from){for(int p=from;p<patternCount;++p)if(!result.skippedPatterns.contains(p))result.skippedPatterns.append(p);};
 // What is found so far, with every pattern not yet finished counted as skipped.
 const auto publish=[&](bool patternsDone){
  if(!progress)return;
  auto partial=mapped(result,original);
  if(!patternsDone)for(int p=0;p<patternCount;++p)partial.skippedPatterns.append(p);
  progress(partial);
 };
 if(name||list){
  QSet<int> taken,spannedKey;
  for(const auto& match:std::as_const(result.matches)){
   QSet<int> spanned;for(const auto& sp:match.spans)spanned.insert(sp.word);
   for(const int w:match.words)(spanned.contains(w)?spannedKey:taken).insert(w);
  }
  const auto full=wrappingLines(ordered);
  QList<QString> plain,literal;for(const auto& word:ordered){plain.append(normalized(word.text));literal.append(literalView(word.text));}
  if(name&&!cancelled()){
   const auto joined=join(literal,ordered,false,QStringLiteral("name"),full);
   for(const auto& f:nameForms(sources.login,sources.realName))for(const auto& words:formHits(joined,f))claim("name",words,taken,result.matches,QStringLiteral("name.account"),&spannedKey);
   // #1942: a shell prompt whose "@" recognition read as a letter or two, or lost
   // ("mriveraPmint:~$", "hsatofinova:~$", "ychenorion:~$"), runs the login into the host,
   // so no word edge ends it. A prompt-shaped word (host, ":", then "~" or "/") that starts
   // with the login, after at most two characters of window edge or caret ("|lsoconnor@…"),
   // is the login's.
   if(const auto login=promptLogin(sources.login);!login.isEmpty())
    for(int w=0;w<ordered.size();++w){
     if(taken.contains(w))continue;
     // #2941: its host may be split at a dot ("mriveraPnode17.corp. invalid:~$"), and so may the login.
     auto prompt=literal.at(w);bool held=promptHolds(prompt,login);
     for(int next=w+1;!held&&next<w+8&&splitName(ordered,next);++next){prompt+=literal.at(next);held=literal.at(next).contains(':')&&promptHolds(prompt,login);}
     if(!held)continue;
     // The words the login reaches into, after the two characters it may follow.
     QList<int> words{w};for(auto length=literal.at(w).size();length<login.size()+2&&w+words.size()<ordered.size()&&splitName(ordered,w+int(words.size()));){length+=literal.at(w+words.size()).size();words.append(w+int(words.size()));}
     claim("name",words,taken,result.matches,QStringLiteral("name.prompt"),&spannedKey);
    }
  }
  // A home folder names the login, so there one character of it may be read wrong, lost or added ("/home/lvates/" for
  // lyates), or rn as m. The slash before it may be read as a letter, or the name in two pieces, when the rest is right.
  // Nowhere else: many names are one letter from an ordinary word (Parker, marker).
  if(name&&!cancelled()&&points(sources.login)>=4){
   static const QRegularExpression home(QStringLiteral("/(?:home|Users)([/\\p{L}|])(([\\p{L}\\p{N}_](?:[\\p{L}\\p{N}._-]*[\\p{L}\\p{N}_-])?)\\.*)")),
    rest(QStringLiteral("^[\\p{L}\\p{N}._-]*[\\p{L}\\p{N}_-]"));
   const auto login=literalView(sources.login);
   const auto same=[&](const QString& text){
    const auto view=[](QString read){return read.replace(QLatin1String("rn"),QLatin1String("m"));};
    return view(literalView(text))==view(login);
   };
   for(int w=0;w<ordered.size();++w)for(auto it=home.globalMatch(plain.at(w));it.hasNext();){
    const auto found=it.next();const bool slash=found.captured(1)==QLatin1String("/");
    // Both pieces first, since the first alone may be one character short ("/home/lyate" "s"). claim() leaves out what is covered already.
    if(slash&&found.capturedEnd()==plain.at(w).size()&&w+1<ordered.size()&&ordered.at(w+1).line==ordered.at(w).line){
     const auto& a=ordered.at(w).rect;const auto& b=ordered.at(w+1).rect;const auto more=rest.match(plain.at(w+1)).captured();
     if(!more.isEmpty()&&b.left()-a.right()-1<=qMax(a.height(),b.height())/2&&same(found.captured(2)+more)){claim("name",{w,w+1},taken,result.matches,QStringLiteral("name.home"),&spannedKey);break;}
    }
    if(!taken.contains(w)&&(same(found.captured(3))||(slash&&editDistance(literalView(found.captured(3)),login)<=1)))claim("name",{w},taken,result.matches,QStringLiteral("name.home"),&spannedKey);
   }
  }
  if(list&&!cancelled()){
   // A list entry matches only whole, with the variations above.
   const auto joined=join(literal,ordered,false,QStringLiteral("list"),full);
   QList<Form> forms;for(const auto& term:sources.terms){auto f=form(termParts(term));if(!f.parts.isEmpty())forms.append(f);}
   std::stable_sort(forms.begin(),forms.end(),[](const Form& a,const Form& b){return a.weight>b.weight;});
   for(const auto& f:std::as_const(forms)){if(cancelled())break;for(const auto& words:formHits(joined,f))claim("list",words,taken,result.matches,QStringLiteral("list.word"),&spannedKey);}
  }
  if(cancelled()){skipRest(0);return mapped(std::move(result),original);}
  publish(false);
  if(patternCount){
   // Patterns see the recognized text as shown (the exact regex as typed): no
   // NFKC, digit or case folding, which are for list words and names only.
   QList<QString> shown;for(const auto& word:ordered)shown.append(word.text);
   // The closed lines first: a name found whole is one match, not the part before its gap and the rest.
   const auto lines=patternSubjects(shown,ordered);auto subjects=closedSubjects(lines,ordered)+lines;
   QStringList texts;Breaks breaks;
   for(const auto& subject:std::as_const(subjects)){
    texts.append(subject.text.text);auto& offsets=breaks.emplace_back();
    if(subject.lineBreak>=0)offsets.append(subject.lineBreak);
    for(const auto& gap:subject.gaps)offsets.append(gap.at);
   }
   const auto asRead=subjects.size();
   // One line per pattern, since a dot of one can hide a host from another. All of them together hold at most as much text as
   // the lines and line pairs as shown, or 100,000 characters, so that many patterns take no time or space from the lines as shown.
   auto repaired=digitSubjects(lines);QList<QSet<QString>> own;QList<PatternDots> dots;QSet<std::pair<qsizetype,QList<qsizetype>>> seen;qsizetype room=0;
   for(const auto& line:lines)room+=line.text.text.size();
   room=qMax<qsizetype>(room,100000);
   for(const auto& pattern:sources.patterns){
    own.append(patternWords(pattern));dots.append(patternDots(pattern));
    for(const auto& line:room>0?dottedSubjects(lines,ordered,dots.last()):QList<Repaired>{}){
     const std::pair key{line.dots,line.changed};const auto size=line.subject.text.text.size();
     if(seen.contains(key)||size>room)continue;
     seen.insert(key);room-=size;repaired.append(line);
    }
   }
   for(const auto& line:repaired){subjects.append(line.subject);texts.append(line.subject.text.text);breaks.append(line.changed);}
   // The outcomes, by pattern. In process (no matcher), the budget is read
   // between patterns; a pattern still running is not stopped.
   QHash<int,PatternOutcome> outcomes;
   if(matcher){for(auto& outcome:matcher(texts,breaks,sources.patterns))if(outcome.pattern>=0&&outcome.pattern<patternCount)outcomes.insert(outcome.pattern,std::move(outcome));}
   else{
    QStringList pending=sources.patterns;
    for(int p=0;p<patternCount;++p){
     if(budgetMs<=0||clock.hasExpired(budgetMs)||cancelled())break;
     matchPatterns(texts,{pending.at(p)},[&](PatternOutcome outcome){outcome.pattern=p;outcomes.insert(p,std::move(outcome));},breaks);
    }
   }
   // Claimed in pattern order, so an earlier pattern's hit wins a word.
   for(int p=0;p<patternCount;++p){
    const auto it=outcomes.constFind(p);
    if(it==outcomes.cend()||!it->finished){result.skippedPatterns.append(p);continue;}
    const auto& words=own.at(p);
    for(const auto& hit:it->hits){
     if(hit.subject<0||hit.subject>=subjects.size())continue;
     const auto& subject=subjects.at(hit.subject);
     if(hit.start<0||hit.length<=0||hit.start+hit.length>subject.text.text.size())continue;
     // A pair's hit only when it crosses the line break, a closed line's only when it crosses a gap in a name.
     if(subject.lineBreak>=0&&!(hit.start<=subject.lineBreak&&hit.start+hit.length>subject.lineBreak))continue;
     if(!subject.gaps.isEmpty()&&!crossesGaps(subject,hit,words))continue;
     if(hit.subject>=asRead&&!repairCounts(repaired.at(hit.subject-asRead),hit,dots.at(p)))continue;
     claim("list",owners(subject.text,hit.start,hit.length),taken,result.matches,QStringLiteral("list.pattern.%1").arg(p+1),&spannedKey);
    }
   }
   publish(true);
  }
 }
 return mapped(std::move(result),original);
}
}
// #1911: words from the second read of an uncertain token's line are matched
// apart from the first read's. Side by side on one row the two readings of a
// line would be taken for one ("SHORT_SHA=2f6424a SHORT_SHA=2f6424a"). The
// second read is matched in the first read's page instead: its words take the
// place of the first read's they overlap, so the words around them (a key's
// name beside or above it, a PEM block's header) still count; read on their own, PEM
// public-key lines were taken for keys. Only matches holding a second-read
// word are added to the first read's; they get what is left of the budget.
namespace {
// #3779: conservative bounding box for character range [from, to) inside a single recognized word.
// Takes the wider of monospace (linear) and proportional character-width estimates so the covered
// substring never leaks on either proportional or monospace fonts while keeping the rest readable.
QRect subWordRect(const RecognizedWord& word,int from,int to) {
 const int len=int(word.text.size());
 if(len<=0||word.rect.width()<=0||(from<=0&&to>=len))return word.rect;
 from=std::clamp(from,0,len);to=std::clamp(to,from,len);
 if(from>=to)return word.rect;
 const auto weight=[](QChar c)->double{
  if(QStringLiteral("ijlI|!.,:;'`").contains(c))return 0.42;
  if(QStringLiteral("frt()[]{}/\\-").contains(c))return 0.58;
  if(QStringLiteral("mwMW@%").contains(c))return 1.45;
  if(c.isUpper()||c=='#'||c=='>')return 1.12;
  return 0.95;
 };
 QList<double> cum(len+1,0.0);
 for(int i=0;i<len;++i)cum[i+1]=cum[i]+weight(word.text.at(i));
 const double total=cum.last()>0.0?cum.last():double(len);
 const double fLeft=from<=0?0.0:qMin(double(from)/double(len),cum[from]/total);
 const double fRight=to>=len?1.0:qMax(double(to)/double(len),cum[to]/total);
 const int w=word.rect.width();
 const int x0=from<=0?word.rect.left():qBound(word.rect.left(),word.rect.left()+int(std::floor(fLeft*w)),word.rect.right());
 const int x1=to>=len?word.rect.right():qBound(x0,word.rect.left()+int(std::ceil(fRight*w))-1,word.rect.right());
 return QRect(QPoint(x0,word.rect.top()),QPoint(x1,word.rect.bottom()));
}
QList<QRect> matchWordRects(const QList<RecognizedWord>& candidates,const Match& match) {
 QHash<int,QList<WordSpan>> byWord;
 for(const auto& sp:match.spans)byWord[sp.word].append(sp);
 QList<QRect> rects;
 for(const int w:match.words){
  if(w<0||w>=candidates.size())continue;
  const auto it=byWord.constFind(w);
  if(it==byWord.cend())rects.append(candidates.at(w).rect);
  else for(const auto& sp:it.value())rects.append(subWordRect(candidates.at(w),sp.from,sp.to));
 }
 return rects;
}
}
Result find(const QList<RecognizedWord>& candidates,const QStringList& chosen,const Sources& sources,int budgetMs,const std::function<void(const Result&)>& progress,const std::atomic_bool* cancel,const PatternMatcher& matcher) {
 QList<int> firstRead,secondRead;
 for(int i=0;i<candidates.size();++i)(candidates.at(i).second?secondRead:firstRead).append(i);
 if(secondRead.isEmpty())return findRead(candidates,chosen,sources,budgetMs,progress,cancel,matcher);
 QElapsedTimer clock;clock.start();
 // The page with the second read in place: a first-read word leaves when a
 // second-read word overlaps it on its row (centre within that word's height),
 // so a token's name beside it stays.
 QList<int> replaced;
 const auto seconds=secondBoxes(candidates);
 for(const int i:std::as_const(firstRead))if(!overlappedBySecond(candidates.at(i).rect,seconds))replaced.append(i);
 replaced+=secondRead;std::sort(replaced.begin(),replaced.end());
 const auto subset=[&](const QList<int>& indexes){QList<RecognizedWord> out;out.reserve(indexes.size());for(const int i:indexes)out.append(candidates.at(i));return out;};
 const auto back=[&](Result result,const QList<int>& indexes,bool onlySecond){
  for(auto& match:result.matches){
   for(auto& word:match.words)word=indexes.at(word);
   for(auto& span:match.spans)span.word=indexes.at(span.word);
  }
  if(onlySecond)result.matches.removeIf([&](const Match& m){return std::none_of(m.words.cbegin(),m.words.cend(),[&](int w){return candidates.at(w).second;});});
  return result;
 };
 const auto merged=[](Result into,const Result& more){
  into.matches+=more.matches;
  for(const int p:more.skippedPatterns)if(!into.skippedPatterns.contains(p))into.skippedPatterns.append(p);
  into.nameUnchecked|=more.nameUnchecked;into.unfinished|=more.unfinished;
  std::stable_sort(into.matches.begin(),into.matches.end(),[](const Match& a,const Match& b){return a.words.first()<b.words.first();});
  return into;
 };
 std::function<void(const Result&)> firstProgress,secondProgress;
 if(progress)firstProgress=[&](const Result& partial){progress(back(partial,firstRead,false));};
 const auto one=back(findRead(subset(firstRead),chosen,sources,budgetMs,firstProgress,cancel,matcher),firstRead,false);
 // The first read's matches are published before the second is matched (Sol on #1920).
 if(progress)progress(one);
 if(cancel&&cancel->load(std::memory_order_relaxed))return one;
 // A second-read match the first read already covers, same kind over the same
 // place, is one finding, not two.
 // Each of its words must lie inside one word of that match, give or take 2 px:
 // a match's bounding box would take in a gap between its rows, and a longer
 // reading reaches past the first one's cover (Sol on #1920).
 const auto under=[&](const QRect& word,const Match& f){
  const auto rects=matchWordRects(candidates,f);
  return std::any_of(rects.cbegin(),rects.cend(),[&](const QRect& r){return r.adjusted(-2,-2,2,2).contains(word);});
 };
 const auto fresh=[&](Result second){
  second.matches.removeIf([&](const Match& m){
   const auto mRects=matchWordRects(candidates,m);
   return std::any_of(one.matches.cbegin(),one.matches.cend(),[&](const Match& f){
    return f.category==m.category&&std::all_of(mRects.cbegin(),mRects.cend(),[&](const QRect& r){return under(r,f);});});});
  return second;
 };
 if(progress)secondProgress=[&](const Result& partial){progress(merged(one,fresh(back(partial,replaced,true))));};
 const int left=budgetMs>0?std::max(0,budgetMs-int(clock.elapsed())):budgetMs;
 return merged(one,fresh(back(findRead(subset(replaced),chosen,sources,left,secondProgress,cancel,matcher),replaced,true)));
}
namespace {
// #2825: small type can move the border between two long runs of a digit (9999990000000006 read as 9999999000000006). A number of
// 16 digits in one word that recognition wasn't sure of is read as the card number it is with the digit on one side of such a
// border taken for the other run's. Both runs have three digits or more, as in test cards and few other numbers. Returns the
// card number, or nothing.
QString cardAtRuns(const QString& word,int confidence) {
 static const QRegularExpression number(QStringLiteral("^[1-9]\\d{15}$"));
 if(confidence>=80||!number.match(word).hasMatch()||luhn(word))return {};
 for(qsizetype k=3;k+3<=word.size();++k){
  const auto left=word.at(k-1),right=word.at(k);
  if(left==right||word.mid(k-3,3)!=QString(3,left)||word.mid(k,3)!=QString(3,right))continue;
  auto longer=word,shorter=word;longer[k]=left;shorter[k-1]=right;
  for(const auto& read:{longer,shorter})if(cardNumber(read))return read;
 }
 return {};
}
// #3784, #3785: when an email address, card number, or phone number wraps onto a second line
// inside one column of a multi-column layout (inbox list, web table, bank statement, calendar),
// OCR's full-width horizontal reading order places adjacent columns' words between line 1 and
// line 2, so join() never sees the wrapped halves adjacent. Build a supplementary Joined view of
// only those non-adjacent same-column wrapped spans that carry explicit wrap evidence.
Joined columnJoin(const QList<QString>& words,const QList<QString>& plain,const QList<RecognizedWord>& candidates,const QString& category,const QList<QString>* columns) {
 Joined joined;
 if(words.size()<2)return joined;
 const auto& widthView=columns?*columns:words;
 struct Chunk {QList<int> words;QRect box;double glyph=8.0;};
 struct Row {QList<Chunk> chunks;QRect box;};
 QList<Row> rows;
 bool multiColumn=false;
 for(int i=0;i<words.size();){
  const int line=candidates.at(i).line;
  int j=i+1;while(j<words.size()&&candidates.at(j).line==line)++j;
  Row row;
  for(int w=i;w<j;++w){
   const bool split=w>i&&columnGap(widthView,candidates,w);
   if(row.chunks.isEmpty()||split)row.chunks.append(Chunk{});
   auto& ch=row.chunks.last();
   ch.words.append(w);
   ch.box=ch.box.united(candidates.at(w).rect);
   row.box=row.box.united(candidates.at(w).rect);
  }
  if(row.chunks.size()>1)multiColumn=true;
  for(auto& ch:row.chunks){
   int chars=0,inked=0;
   for(const int w:ch.words){chars+=int(words.at(w).size());inked+=candidates.at(w).rect.width();}
   ch.glyph=qMax(1.0,double(inked)/qMax(1,chars));
  }
  rows.append(std::move(row));
  i=j;
 }
 if(!multiColumn)return joined;
 const auto local=category=="email"?localJoins(words,candidates):QList<bool>(words.size()+1,false);
 const auto pieces=category=="email"?domainJoins(words,candidates):QList<bool>(words.size(),false);
 const auto appendWords=[&](const QList<int>& ws){
  for(int p=0;p<ws.size();++p){
   const int w=ws.at(p);
   if(p>0){
    const int prev=ws.at(p-1);
    const bool adjacent=w==prev+1;
    const bool noSpace=adjacent&&category=="email"&&(local.at(w)||pieces.at(w)||splitAddress(words.at(prev),words.at(w),candidates.at(prev).rect,candidates.at(w).rect));
    if(!noSpace){joined.text+=' ';joined.owner.append(-1);}
   }
   joined.text+=words.at(w);
   for(qsizetype c=0;c<words.at(w).size();++c)joined.owner.append(w);
  }
 };
 static const QRegularExpression cardWord(QStringLiteral("^[(\"'\\[{]?[0-9][0-9-]*[.,;:)\\]\"']?$")),
  plainCardWord(QStringLiteral("^[(\"'\\[{]?[0-9OIl][0-9OIl-]*[.,;:)\\]\"']?$")),
  mergedCardShape(QStringLiteral("^(?:[1-9]\\d{7}([ -])\\d{4}\\1\\d{4}|[1-9]\\d{3}([ -])\\d{8}\\2\\d{4}|[1-9]\\d{3}([ -])\\d{4}\\3\\d{8})$")),
  phoneWord(QStringLiteral("^[(\"'\\[{+]*[0-9][0-9()./-]*[.,;:)\\]\"']?$")),
  plainLetterLead(QStringLiteral("^[(\"'\\[{]*[A-Za-z]")),
  gluedAreaCode(QStringLiteral("[^\\w]\\(\\d{2,4}\\)$")),
  parenAreaCode(QStringLiteral("^\\(\\d{2,4}\\)$")),
  isoDate(QStringLiteral("^(?:19|20)\\d\\d[-./]\\d{1,2}[-./]\\d{1,2}$")),
  yearWord(QStringLiteral("^[(\"'\\[{]?(?:19|20)\\d\\d[.,;:/\\)\\]\"'-]?$")),
  domainTail(QStringLiteral("^[A-Za-z0-9][A-Za-z0-9-]*\\.[A-Za-z0-9.-]*[A-Za-z]{2,}[.,;:)>\"'\\]\u201D\u2019]*$")),
  localHead(QStringLiteral("^[(\"'<\\[]?[A-Za-z0-9][A-Za-z0-9._-]{1,30}[-_]$"));
 static const QString edgePunct=QStringLiteral(".,;:)\\]\"'([\\{");
 const auto trimPunct=[&](QString s){
  qsizetype a=0,b=s.size();
  while(a<b&&edgePunct.contains(s.at(a)))++a;
  while(b>a&&edgePunct.contains(s.at(b-1)))--b;
  return s.mid(a,b-a);
 };
 const auto hasTallGlyph=[](const QString& s){
  static const QString tall=QStringLiteral("bdfhijkltgpqy()@");
  return std::any_of(s.cbegin(),s.cend(),[&](QChar c){return c.isUpper()||c.isDigit()||tall.contains(c);});
 };
 for(int r=0;r+1<rows.size();++r){
  const auto& row=rows.at(r);
  for(int c=0;c<row.chunks.size();++c){
   const auto& upper=row.chunks.at(c);
   const int leftLimit=c>0?row.chunks.at(c-1).box.right():INT_MIN;
   const int rightLimit=c+1<row.chunks.size()?row.chunks.at(c+1).box.left():INT_MAX;
   const double g=upper.glyph;
   const Chunk* lower=nullptr;
   for(int r2=r+1;r2<rows.size();++r2){
    const auto& nextRow=rows.at(r2);
    if(nextRow.box.top()<=upper.box.top())continue;
    const int maxH=qMax(upper.box.height(),nextRow.box.height());
    if(nextRow.box.top()-upper.box.top()>2.2*maxH)break;
    const Chunk* best=nullptr;int bestScore=INT_MIN;
    for(const auto& u:nextRow.chunks){
     if(u.box.top()<=upper.box.top())continue;
     const int h=qMax(upper.box.height(),u.box.height());
     if(u.box.top()-upper.box.top()>2.2*h||u.box.top()-upper.box.bottom()>1.2*h)continue;
     if(leftLimit!=INT_MIN&&u.box.left()<=leftLimit+int(g))continue;
     if(rightLimit!=INT_MAX&&u.box.left()>=rightLimit-int(g))continue;
     const int overlap=qMin(upper.box.right(),u.box.right())-qMax(upper.box.left(),u.box.left());
     const int leftDiff=std::abs(u.box.left()-upper.box.left());
     if(overlap<=0&&leftDiff>int(3*g))continue;
     const int score=overlap-leftDiff;
     if(score>bestScore){bestScore=score;best=&u;}
    }
    if(best){lower=best;break;}
   }
   if(!lower||lower->words.first()==upper.words.last()+1)continue;
   const int uLast=upper.words.last(),lFirst=lower->words.first();
   const auto& left=words.at(uLast);const auto& right=words.at(lFirst);
   if(left.isEmpty()||right.isEmpty())continue;
   // Compare local column chunk heights and skip when either word lacks tall/descender glyphs so an
   // x-height-only Tesseract domain ("acme.com", ~0.5 em) under a tall upper word is not skipped.
   const int h1=upper.box.height(),h2=lower->box.height();
   if(hasTallGlyph(left)&&hasTallGlyph(right)&&qMin(h1,h2)>0&&qMax(h1,h2)*100>qMin(h1,h2)*135)continue;
   bool joinNoSpace=false;
   QList<int> uSpan,lSpan;
   if(category=="email"){
    if(lineEnd(words,candidates,uLast)!=LineEnd::Text)continue;
    const qsizetype atPos=left.indexOf('@');
    const bool domainWrap=atPos>=0&&!wholeAddress(left)&&!right.contains('@')&&(left.endsWith('-')||left.endsWith('@'))&&domainTail.match(right).hasMatch();
    const bool localWrap=atPos<0&&right.contains('@')&&left.size()<=32&&localHead.match(left).hasMatch()&&domainTail.match(right.mid(right.indexOf('@')+1)).hasMatch();
    if(!domainWrap&&!localWrap)continue;
    int uStart=int(upper.words.size())-1;
    while(uStart>0){
     const int prev=upper.words.at(uStart-1),cur=upper.words.at(uStart);
     if(cur==prev+1&&(local.at(cur)||pieces.at(cur)||splitAddress(words.at(prev),words.at(cur),candidates.at(prev).rect,candidates.at(cur).rect)))--uStart;
     else break;
    }
    int lEnd=1;
    while(lEnd<lower->words.size()){
     const int prev=lower->words.at(lEnd-1),cur=lower->words.at(lEnd);
     if(cur==prev+1&&(pieces.at(cur)||splitAddress(words.at(prev),words.at(cur),candidates.at(prev).rect,candidates.at(cur).rect)))++lEnd;
     else break;
    }
    for(int p=uStart;p<upper.words.size();++p)uSpan.append(upper.words.at(p));
    for(int p=0;p<lEnd;++p)lSpan.append(lower->words.at(p));
    joinNoSpace=true;
   }else if(category=="card"){
    int upStart=int(upper.words.size());
    while(upStart>0&&cardWord.match(words.at(upper.words.at(upStart-1))).hasMatch()&&plainCardWord.match(plain.at(upper.words.at(upStart-1))).hasMatch())--upStart;
    int loEnd=0;
    while(loEnd<lower->words.size()&&cardWord.match(words.at(lower->words.at(loEnd))).hasMatch()&&plainCardWord.match(plain.at(lower->words.at(loEnd))).hasMatch())++loEnd;
    if(upStart==upper.words.size()||loEnd==0)continue;
    // Never join halves of two already-complete stacked card numbers.
    {QStringList uAll,lAll;
     for(int p=upStart;p<upper.words.size();++p)uAll.append(words.at(upper.words.at(p)));
     for(int p=0;p<loEnd;++p)lAll.append(words.at(lower->words.at(p)));
     const QString uFull=trimPunct(uAll.join(' ')),lFull=trimPunct(lAll.join(' '));
     if((digits(uFull)>=13&&cardNumber(uFull))||(digits(lFull)>=13&&cardNumber(lFull)))continue;}
    const bool hyphen=left.endsWith('-');
    // Try upper suffixes and lower prefixes so an unrelated reference number before the card or a
    // trailing numeric cell after it does not push the digit count past 13 or break Luhn.
    bool matched=false;
    for(int s=int(upper.words.size())-1;s>=upStart&&!matched;--s){
     QStringList uParts;for(int p=s;p<upper.words.size();++p)uParts.append(words.at(upper.words.at(p)));
     const QString uText=trimPunct(uParts.join(' '));const int uDigits=digits(uText);
     if(uDigits>=13)break;
     for(int e=1;e<=loEnd&&!matched;++e){
      QStringList lParts;for(int p=0;p<e;++p)lParts.append(words.at(lower->words.at(p)));
      const QString lText=trimPunct(lParts.join(' '));const int lDigits=digits(lText);
      if(lDigits>=13||uDigits+lDigits>19)break;
      if(uDigits+lDigits<13)continue;
      const QString combined=hyphen?(uText+lText):(uText+QLatin1Char(' ')+lText);
      if((cardShaped(combined)||mergedCardShape.match(combined).hasMatch())&&cardNumber(combined)){
       for(int p=s;p<upper.words.size();++p)uSpan.append(upper.words.at(p));
       for(int p=0;p<e;++p)lSpan.append(lower->words.at(p));
       joinNoSpace=hyphen;matched=true;
      }
     }
    }
    if(!matched)continue;
   }else if(category=="phone"){
    if(right.startsWith('+'))continue;
    int upStart=int(upper.words.size());
    while(upStart>0&&phoneWord.match(words.at(upper.words.at(upStart-1))).hasMatch()&&!plainLetterLead.match(plain.at(upper.words.at(upStart-1))).hasMatch())--upStart;
    int loEnd=0;
    while(loEnd<lower->words.size()&&!words.at(lower->words.at(loEnd)).startsWith('+')&&phoneWord.match(words.at(lower->words.at(loEnd))).hasMatch()&&!plainLetterLead.match(plain.at(lower->words.at(loEnd))).hasMatch())++loEnd;
    if(loEnd==0)continue;
    bool gluedArea=false;
    if(upStart==upper.words.size()){
     if(!gluedAreaCode.match(left).hasMatch())continue;
     upStart=int(upper.words.size())-1;
     gluedArea=true;
    }
    const bool hyphen=!gluedArea&&left.endsWith('-');
    // Try upper suffixes (so an unrelated room/ref number before "+1 202 555" is skipped) and
    // lower prefixes longest-first (so "(415)" + "555 0192" takes both lower groups).
    bool matched=false;
    for(int s=int(upper.words.size())-1;s>=upStart&&!matched;--s){
     QStringList uParts;for(int p=s;p<upper.words.size();++p)uParts.append(words.at(upper.words.at(p)));
     const QString uText=uParts.join(' ');
     if(isoDate.match(uText).hasMatch())continue;
     const int uDigits=digits(uText);
     if(uDigits>9&&!hyphen)break;
     const int uGroups=int(numberGroups(uText).size());
     for(int e=loEnd;e>=1&&!matched;--e){
      QStringList lParts;for(int p=0;p<e;++p)lParts.append(words.at(lower->words.at(p)));
      const QString lText=lParts.join(' ');
      if(isoDate.match(lText).hasMatch())continue;
      const int lDigits=digits(lText);
      const int lGroups=int(numberGroups(lText).size());
      if(lDigits>7||uDigits+lDigits<7||uDigits+lDigits>15)continue;
      if(uGroups==1&&lGroups==1&&uDigits==4&&lDigits==4&&yearWord.match(uText).hasMatch()&&yearWord.match(lText).hasMatch())continue;
      const bool hasPlus=!gluedArea&&uParts.first().startsWith('+')&&uGroups>=2&&uDigits>=5&&lGroups==1&&lDigits>=3&&lDigits<=4;
      const bool hasParen=gluedArea?(lDigits>=6&&lDigits<=8):(uParts.size()==1&&parenAreaCode.match(uParts.first()).hasMatch()&&lDigits>=6&&lDigits<=8);
      if(hasPlus||hasParen||hyphen){
       for(int p=s;p<upper.words.size();++p)uSpan.append(upper.words.at(p));
       for(int p=0;p<e;++p)lSpan.append(lower->words.at(p));
       joinNoSpace=hyphen;matched=true;
      }
     }
    }
    if(!matched)continue;
   }
   if(uSpan.isEmpty()||lSpan.isEmpty())continue;
   if(!joined.text.isEmpty()){joined.text+='\n';joined.owner.append(-1);}
   appendWords(uSpan);
   if(!joinNoSpace){joined.text+=' ';joined.owner.append(-1);}
   appendWords(lSpan);
  }
 }
 return joined;
}
QList<Match> findOrdered(const QList<RecognizedWord>& candidates,const QStringList& chosen,bool spellingLinesOut) {
 QList<QString> plain,numbers,hex;
 for(const auto& word:candidates){const auto text=normalized(word.text);plain.append(text);numbers.append(digitView(text));hex.append(hexView(text));if(const auto card=cardAtRuns(numbers.last(),word.confidence);!card.isEmpty())numbers.last()=card;}
 // #2085: the phone rule's own digit view, which keeps an ID's letter prefix (digitView). A bare group
 // of up to four digits before the word on its line ("555", "(555)", "+1"), not a column apart, is a phone's.
 // phoneWidths: the same before a label or a "~" is left out, so a word's glyph width stays true (columnGap).
 QList<QString> phoneDigits,phoneWidths;QList<bool> splitTail(plain.size(),false);
 {static const QRegularExpression group(QStringLiteral("^[(+]?\\d{1,4}\\)?$")),split(QStringLiteral("^[^\\w+]*[SB][0-9OlIi]{1,3}$")),
   tail(QStringLiteral("^(\\d{1,3}-\\d{2,4})(?:[,;|/\\[\\]\\x{00a6}\\x{2502}\\x{2503}\\x{2551}].*)?$"));
  // A short S or B word that recognition split off an ID (B6 73-4266, no wider apart than a word space)
  // reads on into the next word when that word is the ID's tail: one hyphen and fewer than seven digits,
  // so no phone of its own (B6 555-0143 and Suite B6 555-201-3344 keep their phones). A phone label before
  // the word keeps a lone S or B a misread digit (Tel B6 73-4266, Tel S12-3456, Tel : B6 73-4266): a word
  // that names a phone in the same column, past punctuation read as words of their own, or a label that
  // ends in a colon in a column before it (Phone:    B6 73-4266). A word in another column that only holds
  // a phone word (Hotel, Mobile) is a cell, not a label.
  for(qsizetype i=0;i<plain.size();++i){
   const bool sameRun=i>0&&candidates.at(i-1).line==candidates.at(i).line&&!columnGap(plain,candidates,int(i));
   bool labelled=false;
   {// Only a word that is a phone word is a label here: namesPhone's settings and counts (Order No:, Part
    // Number:, Hotel:, Cancelled:) name IDs as often as phones. "Number" or "No" counts after one (Phone No:).
    static const QRegularExpression call(QStringLiteral("^(?:tel|tele|telefon|telefone|telephone|telefono|tlf|phone|ph|mobile|mobil|mob|movil|cell|cel|celular|handy|fax|msisdn|whatsapp|contact|kontakt)[.:#]*$"),QRegularExpression::CaseInsensitiveOption),
     count(QStringLiteral("^(?:number|num|no|nr)[.:#]*$"),QRegularExpression::CaseInsensitiveOption);
    const auto onLine=[&](qsizetype k){return k>=0&&candidates.at(k).line==candidates.at(i).line;};
    const auto phoneWord=[&](qsizetype k){return call.match(plain.at(k)).hasMatch()||(count.match(plain.at(k)).hasMatch()&&onLine(k-1)&&!columnGap(plain,candidates,int(k))&&call.match(plain.at(k-1)).hasMatch());};
    const auto punctuation=[](const QString& w){return std::none_of(w.cbegin(),w.cend(),[](QChar c){return c.isLetterOrNumber();});};
    // Back past words that are only punctuation, within the column; a label that ends in a colon (a form's
    // label) may stand one column before.
    qsizetype k=i-1;bool gap=false;
    while(onLine(k)){
     const bool wide=columnGap(plain,candidates,int(k+1));
     if(wide&&gap)break;
     gap=gap||wide;
     if(!punctuation(plain.at(k))){labelled=phoneWord(k)&&(!gap||plain.at(k).endsWith(':'));break;}
     if(plain.at(k).contains(':')&&onLine(k-1)&&!columnGap(plain,candidates,int(k))&&phoneWord(k-1)){labelled=true;break;}
     --k;
    }}
   const bool afterGroup=(sameRun&&group.match(plain.at(i-1)).hasMatch())||labelled;
   QString next;
   if(!labelled&&i+1<plain.size()&&candidates.at(i+1).line==candidates.at(i).line&&split.match(plain.at(i)).hasMatch()){
    const auto tailMatch=tail.match(numbers.at(i+1));
    if(tailMatch.hasMatch()&&digits(tailMatch.captured(1))<7){
     const auto& a=candidates.at(i).rect;const auto& b=candidates.at(i+1).rect;
     if(b.left()>=a.left()&&b.left()-a.right()<=1.5*double(a.width())/qMax<qsizetype>(1,plain.at(i).size()))next=tailMatch.captured(1);
    }
   }
   phoneDigits.append(digitView(plain.at(i),true,afterGroup,next));phoneWidths.append(phoneDigits.last());
   // The tail is set aside only when reading on is what kept the letter (BI5 555-0143 keeps its phone).
   if(!next.isEmpty()&&phoneDigits.last()!=digitView(plain.at(i),true,afterGroup))splitTail[i+1]=true;
   // A number's first group read with a "~" for the space after it ("020~ 7946 0958", "020~7946 0958") or with the
   // label before it in the same word ("Ref020 7946 0958", "Ref+1 202 555 0142"). Only a trunk 0 or a "+" starts
   // one, and only when the groups after it on the line, up to one that ends in punctuation, make a whole number:
   // 10 or 11 digits after a 0. Two groups of one length around a "~" are a range (0900~1800, 01024~65535).
   {static const QRegularExpression first(QStringLiteral("^([A-Z][a-z]{1,11})?(0\\d{2,4}|\\+\\d{1,3})(?:(~)(\\d{3,8})?)?$")),group(QStringLiteral("^\\d{2,8}[,.;:)]?$"));
    const auto m=first.match(phoneDigits.last());
    if(m.hasMatch()&&(m.capturedLength(1)>0||m.capturedLength(3)>0)){
     int count=digits(m.captured());
     for(qsizetype k=i+1;k<plain.size()&&k<=i+4&&candidates.at(k).line==candidates.at(i).line&&!columnGap(plain,candidates,int(k))&&group.match(plain.at(k)).hasMatch();++k){count+=digits(plain.at(k));if(!plain.at(k).back().isDigit())break;}
     const bool range=m.capturedView(2).startsWith('0')&&m.capturedLength(4)==m.capturedLength(2);
     if(!range&&(m.capturedView(2).startsWith('+')?count>=9&&count<=15:count==10||count==11))phoneDigits.last()=m.captured(2)+(m.capturedLength(4)?QStringLiteral("-")+m.captured(4):QString());
    }}
  }}
 const auto email=emailView(plain,candidates,chosen.contains("email"));
 const auto identifiers=chosen.contains("email")?identifierLines(candidates):QHash<int,int>();
 const QList<QString>* views[4]={&plain,&numbers,&hex,&email};
 const auto full=wrappingLines(candidates);
 QSet<int> taken,keyTaken;QList<Match> matches;
 // #3678: per-word character spans [from, to) inside plain.at(w) claimed by an earlier match, so a shared
 // word is released when a later match sits on the other side of a field separator (comma, semicolon, pipe,
 // broken bar, Unicode vertical table bar, direct slash not following an IP address, or a single "]"/"["
 // where OCR misread a glued pipe). Keeping a list of spans per word avoids merging two disjoint matches at
 // opposite ends of a CSV word into one span that appears to overlap a middle match (e.g. a phone before and
 // a wrapped tail after a card in one CSV cell).
 struct Span {qsizetype from=0,to=0;};
 struct Claim {QList<Span> spans;bool ip=false;bool exact=true;};
 QHash<int,Claim> claimed;
 const auto hasSeparator=[](const QString& text,qsizetype from,qsizetype to,bool allowDirect){
  static const QString bars=QStringLiteral(",;|\u00A6\u2502\u2503\u2551");
  bool slash=false,alnum=false;
  for(qsizetype i=from;i<to;++i){
   const QChar c=text.at(i);
   if(bars.contains(c))return true;
   if(c=='/')slash=true;
   else if(c.isLetterOrNumber())alnum=true;
  }
  if(!allowDirect||alnum)return false;
  return slash||(to-from==1&&(text.at(from)==']'||text.at(from)=='['));
 };
 const auto spanMap=[&](const Joined& joined,const QList<QString>& view,qsizetype start,qsizetype length){
  QHash<int,QList<Span>> spans;
  const qsizetype end=qMin(start+length,joined.owner.size());
  for(qsizetype i=start;i<end;){
   const int w=joined.owner.at(i);
   if(w<0){++i;continue;}
   qsizetype ws=i;while(ws>0&&joined.owner.at(ws-1)==w)--ws;
   qsizetype j=i;while(j<end&&joined.owner.at(j)==w)++j;
   const qsizetype size=plain.at(w).size();
   if(view.at(w).size()==size){
    auto& list=spans[w];const Span s{i-ws,j-ws};
    if(!std::any_of(list.cbegin(),list.cend(),[&](const Span& d){return d.from==s.from&&d.to==s.to;}))list.append(s);
   }
   i=j;
  }
  return spans;
 };
 // #1840: the words an email match took in by a local-part join are claimed
 // last, and only where no other match holds them, so a join never costs
 // another kind its match or an address its match.
 const auto local=chosen.contains("email")?localJoins(email,candidates):QList<bool>();
 QList<QPair<int,QList<int>>> soft;
 // Keys and tokens first: the most specific kind, matched line by line.
 // A key match that overlaps an earlier one keeps its other words: dropping it
 // would leave a token bare because a neighbour claimed one of its words.
 // #3779: words covered only by sub-word spans are tracked in `spannedKey` rather than `taken`
 // so later categories (email, ip, card, phone) matching outside those spans promote the word
 // to whole-word coverage instead of leaving the other secret readable.
 QHash<int,QList<WordSpan>> spannedKey;
 if(chosen.contains("key"))for(auto [words,rules,spans]:keyMatches(candidates,plain)){
  words.erase(std::remove_if(words.begin(),words.end(),[&](int w){return taken.contains(w)||spannedKey.contains(w);}),words.end());
  if(words.isEmpty())continue;
  spans.erase(std::remove_if(spans.begin(),spans.end(),[&](const WordSpan& s){return !words.contains(s.word);}),spans.end());
  QSet<int> spanned;for(const auto& sp:std::as_const(spans)){spanned.insert(sp.word);spannedKey[sp.word].append(sp);}
  for(int w:words)if(!spanned.contains(w)){taken.insert(w);keyTaken.insert(w);}
  matches.append({"key",words,"key."+rules.join(QStringLiteral(",key.")),spans});
 }
 // The rules run in order of specificity; a word belongs to the first match.
 for(const auto& rule:rules()){
  if(!chosen.contains(rule.category))continue;
  struct Pending {QList<int> words;QHash<int,QList<Span>> spans;};
  QList<Pending> pending;
  // Merge the matches that share a word before reserving any word, so a wrapped continuation
  // cannot be discarded merely because its prefix matched the plain view.
  const auto merge=[&](Pending item){
   for(qsizetype i=0;i<pending.size();){
    const auto& prior=pending.at(i);
    if(std::any_of(prior.words.cbegin(),prior.words.cend(),[&](int w){return item.words.contains(w);})){
     for(int w:prior.words){
      const bool had=item.words.contains(w);
      if(!had)item.words.append(w);
      const auto pit=prior.spans.constFind(w);
      if(pit==prior.spans.cend())item.spans.remove(w);
      else if(!had)item.spans.insert(w,pit.value());
      else if(auto cit=item.spans.find(w);cit!=item.spans.end())
       for(const Span& s:pit.value())if(!std::any_of(cit->cbegin(),cit->cend(),[&](const Span& d){return d.from==s.from&&d.to==s.to;}))cit->append(s);
     }
     pending.removeAt(i);i=0;
    }else ++i;
   }
   std::sort(item.words.begin(),item.words.end());pending.append(std::move(item));
  };
  // #1939: card and phone numbers stop at a column gap (columnGap). A card printed with wide, even gaps
  // between its groups is still one card: a last card pass joins across columns and takes only those.
  // #3784, #3785: a columnWrap pass reassembles emails, cards, and phones wrapped inside one column
  // when another column's words stand between line 1 and line 2 in horizontal reading order.
  const bool number=rule.category=="phone"||rule.category=="card";
  struct Pass {bool wrapped;bool columns;bool columnWrap=false;};
  const QList<Pass> passes=rule.category=="email"?QList<Pass>{{false,false},{true,false},{true,true,true}}
                          :rule.category=="card"?QList<Pass>{{false,true},{true,true},{true,true,true},{false,false}}
                          :rule.category=="phone"?QList<Pass>{{false,true},{true,true},{true,true,true}}
                          :QList<Pass>{{false,false},{true,false}};
  for(const auto& [wrapped,columns,columnWrap]:passes){
   const auto& view=rule.category=="phone"?phoneDigits:*views[rule.view];
   const auto joined=columnWrap?columnJoin(view,plain,candidates,rule.category,rule.category=="phone"?&phoneWidths:&view)
                               :join(view,candidates,wrapped,rule.category,full,true,!columns?nullptr:rule.category=="phone"?&phoneWidths:&view);
   const bool spaced=number&&!columns;
   qsizetype offset=0;
   while(offset<joined.text.size()){
    auto found=rule.pattern.match(joined.text,offset);if(!found.hasMatch())break;
    auto length=found.capturedLength();
    qsizetype start=found.capturedStart();
    // #2076: a date with its time in any of the ways files and logs print one is no number to call
    // (timestamp), when the number ends there; a span that starts with an ISO date and is not one
    // whole timestamp is the date, then another number (Updated 2026-11-24 202 555 0143, 2026-11-24 06
    // 12 34 56 78): matching starts again after the date. A "+" dialling form is never a timestamp.
    if(rule.category=="phone"&&!found.captured().startsWith('+')){
     static const QRegularExpression lead(R"(^(?:19|20)\d\d([-./])\d{1,2}\1\d{1,2} )");
     const bool whole=timestampAt(joined.text,found.capturedStart(),found.capturedLength());
     const auto date=lead.match(found.captured());
     if(!whole&&date.hasMatch()&&timestamp(date.captured().trimmed())){offset=found.capturedStart()+date.capturedLength();continue;}
     if(whole){offset=found.capturedEnd();continue;}
    }
    // #2989: a phone number after the status and size of a web server's log line ("GET /call HTTP/1.1" 200 39653 415 555 0143):
    // matching starts again after the size when ten to twelve digits follow it, with single spaces at most. Fewer may be the rest
    // of a number whose start was read together with the size. An address, a date or "120ms" after the number doesn't count. "202 555 0143" right after a request is a phone number itself.
    if(rule.category=="phone"){
     static const QRegularExpression request(QStringLiteral("HTTP/[^\\s\"]{1,4}[\"'\\x{201c}\\x{201d}]+ ?\\z")),counts(QStringLiteral("^[1-5]\\d\\d (?!\\d{3} \\d{4}(?!\\d))\\d+ (?=(\\d+(?![\\w-]|[./:]\\d)(?: \\d{2,}(?![\\w-]|[./:]\\d)){0,4}))"));
     const auto after=counts.match(joined.text.mid(start,48));const auto count=digits(after.captured(1));
     if(count>=10&&count<=12&&request.match(joined.text.mid(qMax<qsizetype>(0,start-12),qMin<qsizetype>(12,start))).hasMatch()){offset=start+after.capturedLength();continue;}
    }
    // #2076: a process's ID in a log line (kwin_wayland_wrapper[1445660]:: unbroken digits in brackets
    // right after a word that names no phone, a colon after them) and a count after a setting that
    // names one (pid=3945093, auid=…, ses=…, max-age=31536000) are no numbers to call. This runs before
    // the long-span retry, so only the count's own value is set aside and matching goes on after it
    // (pid=123456 2025550143). A "+" dialling form is never one, a qualified setting that names a phone
    // keeps its number (phone.pid=), and any other setting does too (ph=, handy=, port=, code=).
    if(rule.category=="phone"&&!found.captured().startsWith('+')){
     const auto& t=joined.text;const auto end=found.capturedEnd();
     // The word or setting name right before start, back to a space or a bracket: letters, digits, _ - .
     const auto nameBefore=[&](qsizetype at){qsizetype k=at;while(k>0&&(t.at(k-1).isLetterOrNumber()||t.at(k-1)=='_'||t.at(k-1)=='-'||t.at(k-1)=='.'))--k;return t.mid(k,at-k);};
     static const QRegularExpression digitsOnly(QStringLiteral("^\\d+$"));
     if(start>=2&&t.at(start-1)=='['&&end+1<t.size()&&t.at(end)==']'&&t.at(end+1)==':'&&digitsOnly.match(found.captured()).hasMatch()){
      const auto name=nameBefore(start-1);
      if(!name.isEmpty()&&!namesPhone(name)){offset=end;continue;}
     }
     if(start>=2&&t.at(start-1)=='='){
      const auto name=nameBefore(start-1);
      static const QSet<QString> counts{"pid","ppid","tid","tgid","pgid","uid","gid","euid","egid","auid","ses","inode","ino","seq","size","bytes","len","length","count","max-age","maxage","ttl","expires","timeout","offset","timestamp","epoch","nonce","rss","vsz"};
      const auto last=name.section(QLatin1Char('.'),-1).toLower();
      if(counts.contains(last)&&!namesPhone(name)){
       qsizetype valueEnd=start;while(valueEnd<end&&t.at(valueEnd).isDigit())++valueEnd;
       // A value that doesn't start with a digit ("(") is no count, nor is one that runs on with a
       // separator (count=202-555-0143: a phone's first group); matching goes on as usual.
       if(valueEnd>start&&(valueEnd==end||t.at(valueEnd)==' ')){offset=valueEnd;continue;}
      }
     }
     // #2085: an ID's letter prefix that recognition read as a word of its own (SO- 202690544), or an S
     // or B word the phone view kept as an ID's start (B6 73-4266): the number right after it, no wider
     // apart than a word space, is the ID's tail. A word that names a
     // phone keeps its number (Tel- 555 0143).
     if(start>=2&&t.at(start-1)==' '&&joined.owner.at(start-1)<0&&joined.owner.at(start-2)>=0&&joined.owner.at(start)>=0){
      const int a=joined.owner.at(start-2),b=joined.owner.at(start);
      static const QRegularExpression prefix(QStringLiteral("^[^\\w+]*[A-Za-z][A-Za-z0-9]+-$"));
      const auto& left=plain.at(a);const auto& ra=candidates.at(a).rect;const auto& rb=candidates.at(b).rect;
      const double glyph=double(ra.width())/qMax<qsizetype>(1,left.size());
      if(candidates.at(a).line==candidates.at(b).line&&rb.left()>=ra.left()&&rb.left()-ra.right()<=1.5*glyph&&((prefix.match(left).hasMatch()&&!namesPhone(left.chopped(1)))||(b==a+1&&splitTail.at(b)))){
       // Only the tail itself: a phone after it is matched as usual (SO- 202673556 555-201-3344).
       // The tail's own digits, not the rest of its word: a phone in the next CSV cell is matched too
       // (SO- 202673556,555-201-3344).
       qsizetype tail=start;while(tail<end&&joined.owner.at(tail)==b)++tail;
       offset=tail;continue;}
     }
     // #2085: spreadsheet cells that run together: an amount with its cents after a space (446.41
     // 16406.68, 889 2601.65) is a cell of its own and leaves the span. A phone written in pairs keeps its
     // last pair (Tel 06.12.34 56.78), and so does a phone whose last group only looks like an amount
     // (Tel 020 7946 09.58, Tel 555 0143 12.50): when what is left is a phone, a dotted pair after it stays
     // in its match, so no group of a phone is left uncovered.
     {static const QRegularExpression amount(QStringLiteral(" \\d+\\.\\d\\d$")),pairs(QStringLiteral("^\\d\\d(?:[ .-]\\d\\d)+$")),pair(QStringLiteral("^ \\d\\d\\.\\d\\d$"));
      if(!pairs.match(t.mid(start,length)).hasMatch()){
       // Every amount cell comes off first; the last one cut goes back only when it is a pair and the
       // rest is a phone (446.41 16406.68 12.50 stays no phone).
       qsizetype keep=-1;
       for(auto cell=amount.match(t.mid(start,length));cell.hasMatch();cell=amount.match(t.mid(start,length))){
        keep=pair.match(cell.captured()).hasMatch()?length:-1;
        length=cell.capturedStart();
       }
       if(keep>=0&&rule.valid(t.mid(start,length)))length=keep;
      }}
    }
    // A greedy phone span may contain two separate numbers. Retry prefixes at
    // word boundaries, then resume at the accepted prefix's end.
    // A card-grouped run whose words are evenly spaced is one printed number, not two to split; a wider
    // gap between its words is two fields (two phone numbers in a table), split as before (#1820).
    const auto evenlySpaced=[&]{
     const auto words=owners(joined,start,length);
     int widest=0,narrowest=INT_MAX;
     for(qsizetype i=1;i<words.size();++i){const auto& a=candidates.at(words.at(i-1)).rect;const auto& b=candidates.at(words.at(i)).rect;if(a.y()!=b.y()&&a.bottom()<b.top())return false;const int gap=qMax(0,b.left()-a.right());widest=qMax(widest,gap);narrowest=qMin(narrowest,gap);}
     return words.size()<2||widest<=2*qMax(narrowest,2)+2;
    };
    // #1939: nor is a longer run of four-digit groups printed evenly (a tracking number).
    const auto fours=[&]{const auto text=joined.text.mid(start,length);const auto groups=numberGroups(text);for(qsizetype i=0;i+1<groups.size();++i)if(groups.at(i).size()!=4)return false;return groups.size()>2&&!text.contains('-');};
    // #2076: one that starts with a date and its time (20261124 215426 555-0123) is the timestamp, then
    // another number: matching starts again after the longest timestamp at a space.
    if(rule.category=="phone"&&rule.valid&&!rule.valid(found.captured())&&digits(found.captured())>15){
     qsizetype stamp=-1;
     for(qsizetype end=found.capturedStart()+1;end<found.capturedEnd();++end)if(joined.text.at(end)==' '&&timestamp(joined.text.mid(found.capturedStart(),end-found.capturedStart())))stamp=end;
     if(stamp>0){offset=stamp;continue;}
    }
    // A span the amount rule above cut short is judged as cut, here and in evenlySpaced and fours
    // (1234.56 5678.90 1234.56; 23456789 87654321 12.50 splits into its two numbers).
    const auto span=joined.text.mid(start,length);const qsizetype spanEnd=start+length;
    if(rule.category=="phone"&&rule.valid&&!rule.valid(span)&&digits(span)>15&&!((cardShaped(span)||fours())&&evenlySpaced())){
     const auto accept=[&](qsizetype end){
      const auto prefix=joined.text.mid(found.capturedStart(),end-found.capturedStart());
      const auto shorter=rule.pattern.match(prefix);
      if(shorter.hasMatch()&&shorter.capturedStart()==0&&shorter.capturedLength()==prefix.size()&&rule.valid(prefix)){length=prefix.size();return true;}
      return false;
     };
     // #1820: the widest gap between the span's words first, where two fields (table columns) meet.
     bool split=false;
     {const auto words=owners(joined,start,length);int widest=-1,after=-1;
      for(qsizetype i=1;i<words.size();++i){const int gap=candidates.at(words.at(i)).rect.left()-candidates.at(words.at(i-1)).rect.right();if(gap>widest){widest=gap;after=words.at(i);}}
      if(after>=0)for(qsizetype end=found.capturedStart();end<spanEnd;++end)if(joined.owner.at(end)==after){qsizetype space=end-1;while(space>found.capturedStart()&&!joined.text.at(space).isSpace())--space;if(space>found.capturedStart()&&joined.text.at(space).isSpace())split=accept(space);break;}}
     if(!split)for(qsizetype end=spanEnd-1;end>found.capturedStart();--end){
      if(!joined.text.at(end).isSpace())continue;
      const auto prefix=joined.text.mid(found.capturedStart(),end-found.capturedStart());
      const auto shorter=rule.pattern.match(prefix);
      if(shorter.hasMatch()&&shorter.capturedStart()==0&&shorter.capturedLength()==prefix.size()&&rule.valid(prefix)){length=prefix.size();break;}
     }
    }
    // #1939: a card beside another number on its row (a reference number, a line number, the expiry
    // after it) fails as one span; the card inside it is tried at the span's word boundaries, from the
    // earliest start and the longest span. Such a card has 15 digits or more, and the span's other words
    // are other fields: a group of four before it, or any group after it, printed with the card's own
    // spacing would continue one longer number (a tracking number, 9362 0664 7516 8861 60), unless an
    // expiry's slash follows (4242 4242 4242 4242 12 / 34) or the card is a large issuer's (#3667: its
    // security code or a price after one space, 4242 4242 4242 4242 123).
    // The run of digit groups the span sits in: the pattern stops at 19 digits, so a card may lie past
    // its end (12 34 4111 1111 1111 1111).
    // #1939: after a card label (Card:, Visa, CC number) a number keeps the earlier card rule alone: the
    // label outweighs its grouping or a counted look (Card: 4110 4111 4112 4113).
    const auto cardValid=[&](qsizetype from,qsizetype length){
     const auto text=joined.text.mid(from,length);
     if(rule.valid(text))return true;
     if(rule.category!="card"||!cardNumber(text)||from>=joined.owner.size()||joined.owner.at(from)<0)return false;
     // #3240, #2921: recognition cuts a card number anywhere ("999" "9998905176763", "9999993961" "601945"):
     // up to 0.10 of the shorter piece's height for any span, or up to 0.24 of the taller piece's height
     // (capped at twice the shorter) when the span has no hyphens and no leading '+', so dashed timestamps,
     // international phone numbers and real-spaced IMEIs stay excluded.
     {const auto inside=owners(joined,from,length);
      const bool leadingPlus=from>0&&(joined.text.at(from-1)=='+'||(from>1&&joined.text.at(from-1)==' '&&joined.text.at(from-2)=='+'));
      const bool allowWide=!text.contains('-')&&!leadingPlus;
      bool cut=inside.size()>1;
      for(qsizetype i=1;cut&&i<inside.size();++i){
       const auto& l=candidates.at(inside.at(i-1));const auto& r=candidates.at(inside.at(i));
       const int gap=r.rect.left()-l.rect.right()-1,lo=qMin(l.rect.height(),r.rect.height()),hi=qMin(qMax(l.rect.height(),r.rect.height()),2*qMax(1,lo));
       cut=l.line==r.line&&r.rect.left()>l.rect.left()&&(gap*10<=lo||(allowWide&&gap*25<=6*hi));
      }
      if(cut&&rule.valid(QString(text).remove(' ')))return true;}
     static const QRegularExpression label(QStringLiteral("^(?:card|cards|visa|mastercard|mc|amex|discover|jcb|diners|maestro|unionpay|cc|ccn|pan|credit|debit|kreditkarte|karte|carte|tarjeta)[:.#]*$"),QRegularExpression::CaseInsensitiveOption);
     const int w=joined.owner.at(from);
     for(int k=w-1;k>=0&&k>=w-2&&candidates.at(k).line==candidates.at(w).line;--k)if(label.match(plain.at(k)).hasMatch())return true;
     return false;
    };
    const bool retry=rule.category=="card"&&rule.valid&&!cardValid(found.capturedStart(),found.capturedLength());
    qsizetype region=found.capturedEnd();
    if(retry)while(region+1<joined.text.size()&&region-found.capturedEnd()<48&&(joined.text.at(region)==' '||joined.text.at(region)=='-')&&joined.text.at(region+1).isDigit()){++region;while(region<joined.text.size()&&joined.text.at(region).isDigit())++region;}
    const auto apart=[&](qsizetype from,qsizetype to){
     const auto inside=owners(joined,from,to-from);
     // A card read as one word (5308-0894-0241-1905) has no spacing of its own to continue.
     if(inside.size()<2||issuedCard(joined.text.mid(from,to-from)))return true;
     int widest=0,narrowest=INT_MAX;
     for(qsizetype i=1;i<inside.size();++i){const int gap=candidates.at(inside.at(i)).rect.left()-candidates.at(inside.at(i-1)).rect.right();widest=qMax(widest,gap);narrowest=qMin(narrowest,gap);}
     // A word on another line, or not to the right, is never part of the same printed number, nor is one
     // whose box overlaps or sits closer than the card's own groups (a clipped cell beside it).
     const auto even=[&](int a,int b){const auto& l=candidates.at(a);const auto& r=candidates.at(b);if(l.line!=r.line||r.rect.left()<=l.rect.left())return false;const int gap=r.rect.left()-l.rect.right();return gap>=0&&gap>=narrowest-narrowest/4-2&&gap<=widest+widest/4+2;};
     if(from>found.capturedStart()){
      const int before=joined.owner.at(from-2);
      // ...a group of four, unless a phone's shorter group comes before it: the phone before a card
      // (+39 380 719 1173) ends in a group of four too.
      qsizetype head=from-2;while(head>found.capturedStart()&&joined.owner.at(head-1)==before)--head;
      const int earlier=head-2>=found.capturedStart()?joined.owner.at(head-2):-1;
      const auto four=[&](int w){return w>=0&&numbers.at(w).size()==4&&digits(numbers.at(w))==4;};
      const bool phone=earlier>=0&&digits(numbers.at(earlier))>=1&&digits(numbers.at(earlier))<=3&&digits(numbers.at(earlier))==numbers.at(earlier).size()-(numbers.at(earlier).startsWith('+')?1:0);
      if(four(before)&&!phone&&even(before,inside.first()))return false;
     }
     if(to<region){
      const int after=joined.owner.at(to+1);
      qsizetype k=region;while(k<joined.text.size()&&joined.text.at(k)==' ')++k;
      const bool expiry=k<joined.text.size()&&joined.text.at(k)=='/';
      if(after>=0&&!expiry&&even(inside.last(),after))return false;
     }
     return true;
    };
    if(retry){
     // Word starts in the span (later ones are reached by matching on after it); from each, the spans
     // of 15 to 19 digits in the run, longest first.
     QList<qsizetype> starts;
     for(qsizetype k=found.capturedStart();k<found.capturedEnd();++k)if(k==found.capturedStart()||joined.text.at(k-1)==' ')starts.append(k);
     bool inner=false;
     for(const auto from:std::as_const(starts)){
      QList<qsizetype> ends;int count=0;
      for(qsizetype k=from;k<=region&&count<=19;++k){
       if((k==region||joined.text.at(k)==' ')&&count>=15)ends.prepend(k);
       if(k<region&&joined.text.at(k).isDigit())++count;
      }
      for(const auto to:std::as_const(ends)){
       if(from==found.capturedStart()&&to==found.capturedEnd())continue;
       // On one line, or across a wrap the wrapped view accepted: a card beside another number shares
       // its row.
       {const auto inside=owners(joined,from,to-from);if(!wrapped&&std::any_of(inside.cbegin(),inside.cend(),[&](int w){return candidates.at(w).line!=candidates.at(inside.first()).line;}))continue;}
       const auto part=joined.text.mid(from,to-from);
       const auto again=rule.pattern.match(part);
       if(again.hasMatch()&&again.capturedStart()==0&&again.capturedLength()==part.size()&&cardValid(from,to-from)&&apart(from,to)){start=from;length=to-from;inner=true;break;}
      }
      if(inner)break;
     }
     // None: matching goes on after the span, as before. A span a diff's or an amount's sign started
     // (-123 38520000023237) resumes at its second word instead, where the earlier rule began (Sol on #1957).
     if(!inner){
      const bool signedStart=found.capturedStart()>0&&(joined.text.at(found.capturedStart()-1)=='-'||joined.text.at(found.capturedStart()-1)=='+');
      offset=signedStart&&starts.size()>1?starts.at(1):found.capturedEnd();continue;
     }
    }
    offset=start+length;
    if(rule.valid&&!cardValid(start,length))continue;
    auto words=owners(joined,start,length);
    if(words.isEmpty())continue;
    // #1939: a counted row judged on its words as read: the wrapped view glues a row's last cell to
    // the next row's first (18 and 17 as 1817), which hides calendar cells from the text's groups.
    if(number&&words.size()>=3&&!(rule.category=="card"&&cardValid(start,length)&&!rule.valid(joined.text.mid(start,length)))
       &&!(rule.category=="phone"&&QRegularExpression(QStringLiteral("^\\+\\d{1,3}(?!\\d)")).match(joined.text.mid(start,length)).hasMatch())){
     QStringList cells;for(const int w:std::as_const(words))cells.append(numbers.at(w));
     if(countedRow(cells.join(' ')))continue;
    }
    // The pass across columns takes only a number grouped as a card is printed whose gaps are even, or
    // no wider than four characters (a box a little off). A looser grouping across columns is a table.
    if(spaced){
     if((!cardShaped(joined.text.mid(start,length))&&!cardWithADigitTwice(joined.text.mid(start,length)))||words.size()<2)continue;
     int widest=0,narrowest=INT_MAX;double glyph=0;
     for(const int w:std::as_const(words))glyph=qMax(glyph,double(candidates.at(w).rect.width())/qMax<qsizetype>(1,numbers.at(w).size()));
     for(qsizetype i=1;i<words.size();++i){const auto& a=candidates.at(words.at(i-1)).rect;const auto& b=candidates.at(words.at(i)).rect;const int gap=qMax(0,b.left()-a.right());widest=qMax(widest,gap);narrowest=qMin(narrowest,gap);}
     if(widest>narrowest+narrowest/4+2&&widest>4*glyph)continue;
    }
    // #1895: a ZIP+4-shaped number after a ZIP word or a state code, and any number on a line that
    // names an ISBN, are no phone numbers; 9XXXX-XXXX alone stays one (a Brazilian mobile).
    if(rule.category=="phone"){
     static const QRegularExpression zip(R"(^\d{5}-\d{4}$)"),zipWord(QStringLiteral("^(?:zip|zip:|zipcode|zip-code|postal|postcode)$"),QRegularExpression::CaseInsensitiveOption);
     static const QSet<QString> states{"AL","AK","AZ","AR","CA","CO","CT","DE","FL","GA","HI","ID","IL","IN","IA","KS","KY","LA","ME","MD","MA","MI","MN","MS","MO","MT","NE","NV","NH","NJ","NM","NY","NC","ND","OH","OK","OR","PA","RI","SC","SD","TN","TX","UT","VT","VA","WA","WV","WI","WY","DC","PR"};
     const int first=words.first();const int line=candidates.at(first).line;
     const auto number=joined.text.mid(start,length);
     // #2076: the pattern starts no number right after a digit's dot, a slash's digits or a longer run,
     // so a date with its time may give it only the time's part: after a slashed date's last slash
     // (2026/11/24 21-54-26) or after the date itself (24.11.2026 21-54-26-123, cut at 17 digits). The
     // date is read back to the left, up to one space, and the whole is judged as one.
     if(start>0&&(joined.text.at(start-1)=='/'||joined.text.at(start-1)==' ')){
      qsizetype from=start-(joined.text.at(start-1)==' '?1:0);
      while(from>0&&(joined.text.at(from-1).isDigit()||joined.text.at(from-1)=='/'||joined.text.at(from-1)=='.'||joined.text.at(from-1)=='-'))--from;
      while(from<start&&!joined.text.at(from).isDigit())++from;
      if(from<start&&timestampAt(joined.text,from,start+length-from))continue;
     }
     if(zip.match(number).hasMatch()){
      // A ZIP+4 is no phone, except one shaped as a Brazilian mobile (9XXXX-XXXX) with no ZIP word or
      // state code before it.
      QString before=first>0&&candidates.at(first-1).line==line?candidates.at(first-1).text:QString();
      while(before.endsWith(',')||before.endsWith(':'))before.chop(1);
      if(!number.startsWith('9')||zipWord.match(before).hasMatch()||states.contains(before))continue;
     }
     // #2076: nor a number with a version in it (67598 26.0909.7058: a ZIP code beside a build number):
     // two dots or more, a first group of one or two digits and a later group of four or more. A "+"
     // dialling form (+44.20.7946.0958), or a number after a word that names a phone (Tel 44 20.7946.0958),
     // keeps it.
     {static const QRegularExpression version(R"((?:^|[^\d.])\d{1,2}(?:\.\d+){2,}(?![\d.]))"),groups(R"(\.\d{4,})"),
       label(QStringLiteral("^(?:tel|tele|telefon|telefone|telephone|telefono|tlf|phone|ph|mobile|mobil|mob|cell|cel|celular|handy|fax|whatsapp|call|contact|kontakt)[.:]*$"),QRegularExpression::CaseInsensitiveOption);
      // ...and only when the version is all but a few digits of it: 5550123 26.10.7058 is a phone,
      // then a version.
      bool versioned=false;
      if(!number.startsWith('+'))for(auto it=version.globalMatch(number);it.hasNext();){const auto v=it.next().captured();if(groups.match(v).hasMatch()&&digits(number)-digits(v)<7)versioned=true;}
      bool labelled=false;
      for(int k=first-1;k>=0&&k>=first-2&&candidates.at(k).line==line;--k)if(label.match(candidates.at(k).text).hasMatch()||namesPhone(candidates.at(k).text))labelled=true;
      // A label stuck to the number's own word (Tel=44, Tel:44).
      {const auto& w=candidates.at(first).text;qsizetype d=0;while(d<w.size()&&!w.at(d).isDigit()&&w.at(d)!='+'&&w.at(d)!='(')++d;if(d>0&&namesPhone(w.left(d)))labelled=true;}
      if(versioned&&!labelled)continue;}
     // Inside an ISBN's own number ("ISBN 978 4 579 64374 5", "ISBN-13: 978-…"): the words after an
     // ISBN word made of digits and hyphens, up to 13 digits.
     {QSet<int> isbnWords;
      for(int w=0;w<candidates.size();++w){
       if(candidates.at(w).line!=line||!candidates.at(w).text.startsWith(QLatin1String("ISBN"),Qt::CaseInsensitive))continue;
       static const QRegularExpression part(QStringLiteral("^[0-9Xx-]+[,.;]?$"));
       // The number ends at its own punctuation ("0-306-40615-2,") or at 10 or 13 digits.
       int count=0;for(int v=w+1;v<candidates.size()&&candidates.at(v).line==line&&count<13&&part.match(candidates.at(v).text).hasMatch();++v){
        isbnWords.insert(v);count+=digits(candidates.at(v).text)+int(candidates.at(v).text.count('X')+candidates.at(v).text.count('x'));
        const auto& t=candidates.at(v).text;if(t.endsWith(',')||t.endsWith(';')||t.endsWith('.')||count==10||count==13)break;}
      }
      if(!isbnWords.isEmpty()&&std::all_of(words.cbegin(),words.cend(),[&](int w){return isbnWords.contains(w);}))continue;}
     // #2955: a web server's log line: the status and the size right after the request ("GET / HTTP/1.1" 200 39653),
     // two bare numbers, not a labelled phone (Tel:415 5550199) or one in the next pane. The request's closing
     // quote or its method has to be there, so "use HTTP/2 415 5550199" stays a phone. The size can bring a nearby row's
     // status along, after it or, in rows set close, before it (200 55639 | 200), and the two can be read as one word (20039653).
     {static const QRegularExpression status(QStringLiteral("^[1-5]\\d\\d$")),size(QStringLiteral("^\\d+[\"',;.]*$")),protocol(QStringLiteral("HTTP/\\d(?:[.,]?\\d)?([\"'\\x{201c}\\x{201d}]*)$")),method(QStringLiteral("(?:GET|POST|HEAD|PUT|PATCH|DELETE|OPTIONS)$"));
      static const QRegularExpression both(QStringLiteral("^[1-5]\\d{3,8}$"));
      const auto otherRow=[&](int w){const auto& a=candidates.at(first).rect;const auto& b=candidates.at(w).rect;return 2*std::abs(a.center().y()-b.center().y())>qMin(a.height(),b.height())&&status.match(plain.at(w)).hasMatch();};
      // On the status's own line: a phone number can wrap right after a request (202 | 555 0143).
      const auto bare=[&](int w){return candidates.at(w).line==line&&size.match(plain.at(w)).hasMatch();};
      const bool counts=words.size()==1?both.match(plain.at(first)).hasMatch():status.match(plain.at(first)).hasMatch()&&((words.size()==2&&bare(words.at(1)))||(words.size()==3&&((bare(words.at(1))&&otherRow(words.at(2)))||(otherRow(words.at(1))&&bare(words.at(2))))));
      if(first>0&&counts&&candidates.at(first-1).line==line&&!columnGap(plain,candidates,first))
       if(const auto end=protocol.match(plain.at(first-1));end.hasMatch()&&(end.capturedLength(1)>0||(first>2&&candidates.at(first-3).line==line&&method.match(plain.at(first-3)).hasMatch())))continue;}
     // #1939: a count, not a number to call: a size in an `ls -l` row (a month and day follow it), a
     // row of `free` (Mem:, Swap:), an amount before its currency (1 234 567 €).
     {static const QSet<QString> months{"jan","feb","mar","apr","may","jun","jul","aug","sep","oct","nov","dec"};
      static const QSet<QString> meters{"mem:","swap:","total:","-/+","mem","swap","total"};
      static const QRegularExpression currency(QStringLiteral("^(?:[\\x{20ac}$\\x{00a3}\\x{00a5}\\x{20b9}\\x{20bd}]|EUR|USD|GBP|CHF|JPY|kr|z\\x{0142})[.,;]?$"),QRegularExpression::CaseInsensitiveOption);
      const int last=words.last();
      const QString after=last+1<candidates.size()&&candidates.at(last+1).line==line?candidates.at(last+1).text:QString();
      const QString next=last+2<candidates.size()&&candidates.at(last+2).line==line?candidates.at(last+2).text:QString();
      static const QRegularExpression day(QStringLiteral("^\\d{1,2}$"));
      // Each of these is one unbroken run of digits, which a number to call written that way also is, so
      // each needs its own context.
      static const QRegularExpression unbroken(QStringLiteral("^\\d+$"));
      const bool bare=unbroken.match(number).hasMatch();
      // An `ls -l` size: the row starts with a file mode (-rw-r--r--) and a month and day follow.
      static const QRegularExpression mode(QStringLiteral("^[-dlcbps][-rwxsStT]{9}[.+@]?$"));
      int head=first;while(head>0&&candidates.at(head-1).line==line)--head;
      if(bare&&mode.match(candidates.at(head).text).hasMatch()&&months.contains(after.toLower())&&day.match(next).hasMatch())continue;
      // #2076: ...or an ISO date (ls -l --time-style=long-iso: 2461343 2026-10-27), read apart or with the size.
      {static const QRegularExpression iso(R"(^((?:19|20)\d\d)-(\d\d)-(\d\d)$)"),sized(R"(^\d+ ((?:19|20)\d\d)-(\d\d)-(\d\d)$)");
       const auto real=[](const QRegularExpressionMatch& d){return d.hasMatch()&&QDate(d.captured(1).toInt(),d.captured(2).toInt(),d.captured(3).toInt()).isValid();};
       // The size is the fifth field (mode, links, owner, group, size), or the fourth with ls -o or -g.
       if(mode.match(candidates.at(head).text).hasMatch()&&(first-head==4||first-head==3)&&((bare&&real(iso.match(after)))||real(sized.match(number))))continue;}
      // A `free` row: the row starts with Mem:, Swap:, Total: or -/+, only numbers lie between, the row
      // holds at least three counts, and free's header is above it.
      {static const QRegularExpression count(QStringLiteral("^[0-9.,]+[KMGTi]?$"));
       int label=first-1;while(label>=0&&candidates.at(label).line==line&&count.match(candidates.at(label).text).hasMatch())--label;
       // A colon recognition read as its own word (Mem :).
       if(label>head&&candidates.at(label).text==QLatin1String(":"))--label;
       int counts=0;for(int w=head;w<candidates.size()&&candidates.at(w).line==line;++w)if(count.match(candidates.at(w).text).hasMatch())++counts;
       // ...under free's own header (total used free) a few rows up.
       bool header=false;
       for(int w=head-1;w>=0&&candidates.at(w).line>=line-3&&!header;--w)if(candidates.at(w).text.compare(QLatin1String("used"),Qt::CaseInsensitive)==0)
        for(int v=w+1;v<candidates.size()&&candidates.at(v).line==candidates.at(w).line;++v)if(candidates.at(v).text.compare(QLatin1String("free"),Qt::CaseInsensitive)==0)header=true;
       if(bare&&label>=0&&label==head&&counts>=3&&header&&meters.contains(candidates.at(label).text.toLower()))continue;}
      // An order number: "#" right before an unbroken run, after a word that names one (Order #10234567)
      // or right after a time (a receipt's line, 19:54:46 #4091291). Telefon # or Account # keeps it.
      {const auto& word=candidates.at(first).text;const auto at=word.indexOf(QRegularExpression(QStringLiteral("\\d")));
       static const QRegularExpression orderLabel(QStringLiteral("^(?:order|orders|invoice|receipt|ticket|issue|bug|case|ref|reference|po|item|transaction|txn|confirmation|booking|reservation|shipment|pr|build|job|run)[.:]*$"),QRegularExpression::CaseInsensitiveOption);
       // The word before, past a colon recognition read as its own word (Order : #10234567).
       // A "#" read as its own word counts too (Order # 10234567).
       const bool loneHash=at==0&&first>head&&plain.at(first-1)==QLatin1String("#");
       int before=loneHash?first-2:first-1;if(before>=head&&before>=0&&candidates.at(before).text==QLatin1String(":"))--before;
       const QString label=at>1?word.left(at-1):before>=head&&before>=0?candidates.at(before).text:QString();
       static const QRegularExpression time(QStringLiteral("^\\d{1,2}:\\d{2}(?::\\d{2})?$"));
       // #1975: and after any other word than one that names a number to call or an account: a
       // run's or an order's number ("helpers #1714797062", GitHub Actions; "Delivered #523878536"). With
       // no word before it, it stays a phone (Sol S6 on #1976); punctuation alone (a bullet, "/.") is passed
       // over to the word before it.
       QString context=label;
       {static const QRegularExpression mark(QStringLiteral("[\\p{L}\\p{N}]"));
        if(!mark.match(context).hasMatch()){context.clear();for(int k=at>1?first-1:before-1;k>=head&&k>=0;--k)if(mark.match(candidates.at(k).text).hasMatch()){context=candidates.at(k).text;break;}}}
       static const QRegularExpression calling(QStringLiteral("^(?:tel|tele|telefon|telefone|telephone|telefono|t\\x{00e9}l\\x{00e9}phone|tlf|phone|ph|mobile|mobil|mob|movil|m\\x{00f3}vil|cell|cel|celular|handy|fax|whatsapp|call|contact|kontakt|account|acct|konto|number|num|no|nr)[.:]*$"),QRegularExpression::CaseInsensitiveOption);
       if(bare&&((at>=1&&word.at(at-1)=='#')||loneHash)&&(orderLabel.match(label).hasMatch()||time.match(label).hasMatch()||(!context.isEmpty()&&!calling.match(context).hasMatch())))continue;}
      if(currency.match(after).hasMatch())continue;
      // A browser's build date in a user agent (Gecko/20100101).
      static const QRegularExpression product(QStringLiteral("^[(\\[]?Gecko/\\d"));
      if(bare&&product.match(candidates.at(first).text).hasMatch())continue;}
    }
    // #1939: a section or a version numbered in four parts is no address (Section 1.2.3.4, Version 2.11.7.54).
    if(rule.category=="ip"&&rule.view==1){
     static const QRegularExpression label(QStringLiteral("^(?:section|sect\\.?|\\x{00a7}|chapter|clause|article|rule|version|ver\\.?|release|build|firmware|kernel|revision|rev\\.?)[:.]?$"),QRegularExpression::CaseInsensitiveOption);
     const int first=words.first();
     if(first>0&&candidates.at(first-1).line==candidates.at(first).line&&label.match(candidates.at(first-1).text).hasMatch())continue;
     // #1975: nor one after a version requirement's operator (gem 'rails', '>= 8.1.4.1'; ~> 8.1.4.1). Not
     // == or !=, which filters compare addresses with (ip.addr == 192.168.0.1; Sol S4 on #1976).
     static const QRegularExpression requirement(QStringLiteral("^[\"'(\\[]?(?:>=|<=|~>|\\^|~=)$"));
     if(first>0&&candidates.at(first-1).line==candidates.at(first).line&&requirement.match(candidates.at(first-1).text).hasMatch())continue;
    }
    // #1942: a mail header's message identifiers (Message-ID, In-Reply-To, References)
    // are shaped like addresses and are none.
    if(rule.category=="email"){
     const auto header=identifiers.constFind(candidates.at(words.first()).line);
     if(header!=identifiers.cend()&&!words.contains(*header))continue;
    }
    merge({words,spanMap(joined,view,start,length)});
   }
  }
  if(rule.category=="card"||rule.category=="ip"){
   QList<QList<int>> foundWords;foundWords.reserve(pending.size());
   for(const auto& item:std::as_const(pending))foundWords.append(item.words);
   for(const auto& words:issuedCards(plain,candidates,foundWords,rule.category=="ip"?rule.view:0))merge({words,{}});
  }
  if(rule.category=="card")for(const auto& words:ibanMatches(plain,candidates))merge({words,{}});
  // Last, so a word that an address holds already stays its own.
  if(rule.category=="email"){
   // An address in pieces takes the place of a part of it that the email rule took for one (emil@papermoon example, of "emil@papermoon example org").
   for(const auto& words:columnAddresses(plain,email,candidates)){
    const auto inside=[&](int w){return words.contains(w);};
    const auto part=[&](const Pending& prior){return prior.words.size()<words.size()&&std::all_of(prior.words.cbegin(),prior.words.cend(),inside);};
    if(words.size()>1&&std::none_of(words.cbegin(),words.cend(),[&](int w){return taken.contains(w);})&&std::all_of(pending.cbegin(),pending.cend(),[&](const Pending& prior){return part(prior)||std::none_of(prior.words.cbegin(),prior.words.cend(),inside);}))pending.removeIf(part);
    pending.append({words,{}});
   }
   for(const auto& words:domainColumns(plain,candidates,identifiers,spellingLinesOut))pending.append({words,{}});
  }
  for(auto item:pending){
   auto& words=item.words;
   QList<int> joined;
   if(rule.category=="email")for(const int w:std::as_const(words))if(local.value(w+1)&&words.contains(w+1))joined.append(w);
   words.erase(std::remove_if(words.begin(),words.end(),[&](int w){return joined.contains(w);}),words.end());
   // #3779: if this match touches a word only partially covered by a key span, check whether every
   // hit on that word already lies inside the key's span (e.g. a numeric passcode matching phone);
   // otherwise promote the word to whole-word coverage so the other secret in the word is covered.
   if(!spannedKey.isEmpty()&&std::any_of(words.cbegin(),words.cend(),[&](int w){return spannedKey.contains(w);})){
    bool allInside=true;
    for(const int w:std::as_const(words)){
     const auto kit=spannedKey.constFind(w);
     if(kit==spannedKey.cend()){allInside=false;continue;}
     const auto sit=item.spans.constFind(w);
     const bool inside=sit!=item.spans.cend()&&!sit->isEmpty()&&std::all_of(sit->cbegin(),sit->cend(),[&](const Span& s){
      return std::any_of(kit->cbegin(),kit->cend(),[&](const WordSpan& ks){return ks.from<=s.from&&ks.to>=s.to;});
     });
     if(!inside){
      allInside=false;
      for(auto& m:matches)if(m.words.contains(w))m.spans.erase(std::remove_if(m.spans.begin(),m.spans.end(),[&](const WordSpan& s){return s.word==w;}),m.spans.end());
      spannedKey.remove(w);taken.insert(w);keyTaken.insert(w);
     }
    }
    if(allInside)continue;
   }
   // #1941: a phone or card match whose only taken words are a key's keeps the rest while the rest is still a
   // number of its kind: one joined across a column to a recovery code or a seed word ("+91 98828 72263" "21.")
   // stays covered. The whole number was validated: what the key left of it stays covered (Sol on #1952: "212 555"
   // beside a code).
   // #1939, #3667, #3678: likewise when one word holds the end of one field and the start of the next, joined by
   // a comma, semicolon, pipe, broken bar, Unicode table bar or a direct slash (alice@example.com|+1 202 555 0143,
   // 4111 1111 1111 1111|alice@example.com): an earlier match that holds its side of the separator already covers
   // that shared word, while overlapping matches (host|192.168.10.20 200) and CIDR prefixes (2001:db8::1/64 8080 443)
   // stay blocked. Both apply in one pass, so a number between an address and a key keeps its middle (Sol on #1957).
   {const bool number=rule.category=="phone"||rule.category=="card";const int first=words.value(0,-1);
    const auto separated=[&](int w){
     const auto prev=claimed.constFind(w);
     if(prev==claimed.cend())return false;
     if(!prev->exact)return hasSeparator(plain.at(w),0,plain.at(w).size(),false);
     const auto cur=item.spans.constFind(w);
     if(cur==item.spans.cend())return hasSeparator(plain.at(w),0,plain.at(w).size(),false);
     for(const Span& s:cur.value())
      for(const Span& p:prev->spans){
       const bool ok=p.to<=s.from?hasSeparator(plain.at(w),p.to,s.from,!prev->ip)
                    :s.to<=p.from?hasSeparator(plain.at(w),s.to,p.from,true):false;
       if(!ok)return false;
      }
     return true;
    };
    const auto released=[&](int w){return taken.contains(w)&&((number&&keyTaken.contains(w))||(rule.category=="card"&&w==first&&plain.at(w).contains('@'))||(rule.category!="email"&&(separated(w)||(keyTaken.contains(w)&&hasSeparator(plain.at(w),0,plain.at(w).size(),false)))));};
    if(!words.isEmpty()&&std::any_of(words.cbegin(),words.cend(),released)&&!std::all_of(words.cbegin(),words.cend(),released)
       &&std::all_of(words.cbegin(),words.cend(),[&](int w){return !taken.contains(w)||released(w);}))
     words.erase(std::remove_if(words.begin(),words.end(),released),words.end());}
   if(words.isEmpty()||std::any_of(words.cbegin(),words.cend(),[&](int w){return taken.contains(w);}))continue;
   for(int w:words){
    taken.insert(w);
    const auto it=item.spans.constFind(w);
    claimed.insert(w,{it!=item.spans.cend()?it.value():QList<Span>{},rule.category=="ip",it!=item.spans.cend()});
   }
   matches.append({rule.category,words,ruleName(rule)});
   if(!joined.isEmpty())soft.append({int(matches.size())-1,joined});
  }
 }
 for(const auto& [index,words]:std::as_const(soft)){
  auto& match=matches[index].words;
  for(const int w:words)if(!taken.contains(w)){taken.insert(w);match.append(w);}
  std::sort(match.begin(),match.end());
 }
 std::sort(matches.begin(),matches.end(),[](const Match& a,const Match& b){return a.words.first()<b.words.first();});
 return matches;
}
}
namespace {
// How far a cover may reach from the matched box `box` towards the nearest
// unmatched word's box `other` (direction `dir`, -1 left or +1 right), or
// nullopt to keep the whole margin. Recognized boxes can each be off by about
// a glyph (#1838: at 13 px a box ended 4 px short of its digit and the next
// word's box began 6 px before its "i"), so with the image the cover runs to
// the far side of the blank space before the neighbour, checked over every row
// the mark covers, and leaves that space's last column uncovered.
// - The neighbour's box edge is trusted only where the picture agrees: within
//   a pixel of it, ink starts right after a blank column. The space is the
//   blank run just before that ink.
// - Otherwise the edge may sit in the space, in a gap inside the match, or on
//   a matched glyph: the cover goes past the blank or ink there and the ink
//   after it, to the next blank run. A misplaced box can then cost the
//   neighbour a glyph, never show a matched one.
// The paper is the median of the line spacing outside the mark. With no clean
// spacing, no blank run in reach, or any transparency (what shows there
// depends on the viewer), nothing is clipped. Without the image, the
// neighbour's box is the limit.
std::optional<int> reach(const QImage& image,const QRect& box,const QRect& other,int dir,double glyph,int pad){
 const int edge=dir>0?box.right():box.left(),neighbour=dir>0?other.left():other.right();
 if(image.isNull()){const int gap=qMax(1,box.height()/10);return dir>0?qMax(edge,neighbour-1-gap):qMin(edge,neighbour+1+gap);}
 const int slack=int(std::ceil(glyph));
 // From the matched box's own edge column, which a box can overshoot onto the space.
 // Its far end is clipped to the image; the edge itself is inside it.
 const QRect window=QRect(QPoint(qMin(edge,neighbour+dir*slack),box.top()-pad),QPoint(qMax(edge,neighbour+dir*slack),box.bottom()+pad)).intersected(image.rect());
 if(window.isEmpty()||edge<window.left()||edge>window.right())return std::nullopt;
 const QRect around=window.adjusted(0,-pad,0,pad).intersected(image.rect());
 const auto band=image.copy(around).convertToFormat(QImage::Format_ARGB32);
 const int first=window.top()-around.top(),last=window.bottom()-around.top();
 QList<int> channels[3];
 for(int y=0;y<band.height();++y){
  const auto* line=reinterpret_cast<const QRgb*>(band.constScanLine(y));
  for(int x=0;x<band.width();++x){
   if(qAlpha(line[x])!=255)return std::nullopt;
   if(y>=first&&y<=last)continue;
   channels[0].append(qRed(line[x]));channels[1].append(qGreen(line[x]));channels[2].append(qBlue(line[x]));
  }
 }
 if(channels[0].isEmpty())return std::nullopt;
 int paper[3];
 for(int k=0;k<3;++k){auto c=channels[k];std::nth_element(c.begin(),c.begin()+c.size()/2,c.end());paper[k]=c.at(c.size()/2);}
 const auto distance=[&](int r,int g,int b){return qMax(std::abs(r-paper[0]),qMax(std::abs(g-paper[1]),std::abs(b-paper[2])));};
 // Spacing with much else in it (a neighbouring line's ink, a pattern) is no
 // measure of the paper.
 qsizetype stray=0;for(qsizetype i=0;i<channels[0].size();++i)if(distance(channels[0].at(i),channels[1].at(i),channels[2].at(i))>24)++stray;
 if(stray*4>channels[0].size())return std::nullopt;
 // A column is blank when no pixel the mark would cover is further from the
 // paper than a faint anti-aliased edge: 8% of the ink's contrast, within 4 to 24.
 int contrast=0;
 for(int y=first;y<=last;++y){const auto* line=reinterpret_cast<const QRgb*>(band.constScanLine(y));for(int x=0;x<band.width();++x)contrast=qMax(contrast,distance(qRed(line[x]),qGreen(line[x]),qBlue(line[x])));}
 const int faint=std::clamp(contrast*8/100,4,24);
 // Columns counted from the matched box's edge (0) towards the neighbour.
 const int count=band.width();
 QList<bool> blank(count,true);
 for(int y=first;y<=last;++y){
  const auto* line=reinterpret_cast<const QRgb*>(band.constScanLine(y));
  for(int i=0;i<count;++i){const QRgb c=line[dir>0?i:count-1-i];if(blank[i]&&distance(qRed(c),qGreen(c),qBlue(c))>faint)blank[i]=false;}
 }
 const int at=dir*(neighbour-edge);
 int end=-1; // the last blank column of the space
 const auto runBefore=[&](int i){int n=0;while(i-1-n>=0&&blank[i-1-n])++n;return n;};
 // The box edge agrees with the picture when an ink start (ink right after a
 // blank column) is within a pixel of it: boxes are often a pixel off. That
 // ink is the neighbour's only if the blank before it is at least as wide as
 // the next one after it: a word space is wider than a gap between glyphs, so
 // a narrower one makes it more likely a last matched glyph.
 for(int d=0;d<=1&&end<0;++d)for(const int i:{at-d,at+d}){
  if(end>=0||i<1||i>=count||blank[i]||!blank[i-1])continue;
  int j=i;while(j<count&&!blank[j])++j;
  int after=0;while(j+after<count&&blank[j+after])++after;
  if(runBefore(i)>=after)end=i-1;
 }
 if(end<0){
  // Past whatever lies at the edge and the ink after it, to the next blank run.
  int i=at;
  while(i<count&&blank[i])++i;
  while(i<count&&!blank[i])++i;
  if(i>=count)return std::nullopt;
  while(i+1<count&&blank[i+1])++i;
  end=i;
 }
 return edge+dir*qMax(0,end-1);
}
// #2825: whether a key's text runs on through the hole between two of its words on a row, where recognition dropped some of
// its characters: at most ten line heights wide, with no blank run in it as wide as the lower of the two words is tall.
// Windows and table columns stand further apart than that.
bool inkAcross(const QImage& image,const QRect& left,const QRect& right) {
 const QRect hole=QRect(QPoint(left.right()+1,qMax(left.top(),right.top())),QPoint(right.left()-1,qMin(left.bottom(),right.bottom()))).intersected(image.rect());
 const int widest=qMin(left.height(),right.height());
 if(hole.isEmpty()||hole.width()>10*qMax(left.height(),right.height()))return false;
 const auto band=image.copy(hole).convertToFormat(QImage::Format_ARGB32);
 QHash<QRgb,int> colors;QRgb paper=0;int most=0;
 for(int y=0;y<band.height();++y){const auto* line=reinterpret_cast<const QRgb*>(band.constScanLine(y));for(int x=0;x<band.width();++x)if(const int n=++colors[line[x]];n>most){most=n;paper=line[x];}}
 for(int x=0,run=0;x<band.width();++x){
  bool blank=true;
  for(int y=0;blank&&y<band.height();++y){const QRgb c=reinterpret_cast<const QRgb*>(band.constScanLine(y))[x];blank=std::abs(qRed(c)-qRed(paper))<=24&&std::abs(qGreen(c)-qGreen(paper))<=24&&std::abs(qBlue(c)-qBlue(paper))<=24&&std::abs(qAlpha(c)-qAlpha(paper))<=24;}
  run=blank?run+1:0;if(run>=widest)return false;
 }
 return true;
}
// Whether the unmatched word `other` beside the matched box `box` (direction
// `dir`, -1 left or +1 right) is part of the same secret, joined to it by
// punctuation recognition dropped: "jane.doe@example.com" read as "jane" and
// "doe@example.com" with a word space's gap between the boxes (#1854). It is
// when, between the two boxes, there is a blob of ink (4-connected, since a
// dot can touch the next glyph at a corner) that touches neither box's columns
// and is at most half the row's height, such as a dot, comma, hyphen or
// underscore, and no blank run from the matched ink to the neighbour's box is
// wider than a quarter glyph, as a word space is. The edge of a glyph a box
// cut off is part of that glyph's blob, and a whole glyph is taller. Blobs are
// read at half the text's contrast and at a quarter, so a solid dot whose
// anti-aliased edge touches a letter, and a faint 2 px dot, are both seen.
// Paper and blank columns are measured as reach() does. Joining only adds to a
// cover; without the picture nothing is joined.
bool joined(const QImage& image,const QRect& box,const QRect& other,int dir,double glyph,int pad){
 if(image.isNull())return false;
 const int edge=dir>0?box.right():box.left(),near=dir>0?other.left():other.right(),at=dir*(near-edge),slack=int(std::ceil(glyph));
 if(at<2)return false;
 const QRect window=QRect(QPoint(qMin(edge-dir*slack,near+dir*slack),box.top()-pad),QPoint(qMax(edge-dir*slack,near+dir*slack),box.bottom()+pad)).intersected(image.rect());
 const auto index=[&](int x){return dir*(x-edge);}; // columns counted from the edge (0) towards the neighbour
 if(window.isEmpty()||!window.contains(QPoint(edge,window.top()))||!window.contains(QPoint(near,window.top())))return false;
 const QRect around=window.adjusted(0,-pad,0,pad).intersected(image.rect());
 const auto band=image.copy(around).convertToFormat(QImage::Format_ARGB32);
 const int first=window.top()-around.top(),last=window.bottom()-around.top();
 QList<int> channels[3];
 for(int y=0;y<band.height();++y){
  const auto* line=reinterpret_cast<const QRgb*>(band.constScanLine(y));
  for(int x=0;x<band.width();++x){
   if(qAlpha(line[x])!=255)return false;
   if(y>=first&&y<=last)continue;
   channels[0].append(qRed(line[x]));channels[1].append(qGreen(line[x]));channels[2].append(qBlue(line[x]));
  }
 }
 if(channels[0].isEmpty())return false;
 int paper[3];
 for(int k=0;k<3;++k){auto c=channels[k];std::nth_element(c.begin(),c.begin()+c.size()/2,c.end());paper[k]=c.at(c.size()/2);}
 const auto distance=[&](QRgb c){return qMax(std::abs(qRed(c)-paper[0]),qMax(std::abs(qGreen(c)-paper[1]),std::abs(qBlue(c)-paper[2])));};
 qsizetype stray=0;for(qsizetype i=0;i<channels[0].size();++i)if(qMax(std::abs(channels[0].at(i)-paper[0]),qMax(std::abs(channels[1].at(i)-paper[1]),std::abs(channels[2].at(i)-paper[2])))>24)++stray;
 if(stray*4>channels[0].size())return false;
 // Each pixel's distance from the paper over the mark's rows, by column index.
 const int lo=qMin(index(window.left()),index(window.right())),hi=qMax(index(window.left()),index(window.right()));
 const int rows=last-first+1,width=hi-lo+1;
 QList<int> ink(rows*width,0);int contrast=0;
 for(int y=0;y<rows;++y){
  const auto* line=reinterpret_cast<const QRgb*>(band.constScanLine(first+y));
  for(int x=0;x<band.width();++x){const int d=distance(line[x]);ink[y*width+index(around.left()+x)-lo]=d;contrast=qMax(contrast,d);}
 }
 const int faint=std::clamp(contrast*8/100,4,24);
 const auto blank=[&](int i){for(int y=0;y<rows;++y)if(ink.at(y*width+i-lo)>faint)return false;return true;};
 int i=0;while(i>lo&&blank(i))--i; // the edge word's last ink
 if(blank(i))return false;
 const int space=qMax(1,int(glyph/4));
 for(int run=0;++i<=at;)if(blank(i)){if(++run>space)return false;}else run=0;
 for(const int share:{2,4}){
  QList<bool> seen(rows*width,false);
  const auto solid=[&](int y,int x){return ink.at(y*width+x-lo)*share>=contrast;};
  for(int y=0;y<rows;++y)for(int x=1;x<at;++x){
   if(!solid(y,x)||seen.at(y*width+x-lo))continue;
   int left=x,right=x,top=y,bottom=y,pixels=0;QList<QPair<int,int>> todo{{x,y}};seen[y*width+x-lo]=true;
   while(!todo.isEmpty()){
    const auto [px,py]=todo.takeLast();++pixels;
    left=qMin(left,px);right=qMax(right,px);top=qMin(top,py);bottom=qMax(bottom,py);
    for(const auto& [dx,dy]:{QPair<int,int>{1,0},{-1,0},{0,1},{0,-1}}){
     const int nx=px+dx,ny=py+dy;
     if(ny<0||ny>=rows||nx<lo||nx>hi||seen.at(ny*width+nx-lo)||!solid(ny,nx))continue;
     seen[ny*width+nx-lo]=true;todo.append({nx,ny});
    }
   }
   // At half the contrast a lone pixel can be the core of a letter's edge (the foot of a "j"),
   // so a blob there needs two.
   if(left>=1&&right<at&&(bottom-top+1)*2<=box.height()&&(share==4||pixels>=2))return true;
  }
 }
 return false;
}
// #2988: whether the picture shows an underscore between two words of a line that recognition read apart ("ansel"
// "thistledown@…" for ansel_thistledown@…). It is a level stroke low in the gap, about half the line's height long, in the
// text's own color, with nothing above it. An underlined link, a border or an editor's line under a misspelt word
// runs on below the letters, or is not level, or has another color.
bool underscored(const QImage& image,const QRect& left,const QRect& right) {
 if(image.isNull())return false;
 const int height=qMax(left.height(),right.height()),middle=(left.right()+right.left())/2;
 // Below the words: how far down a stroke can stand, its own rows and the rows that have to be empty under it.
 const int reach=qMax(2,3*height/10),empty=qMax(1,height/8);
 const QRect area=QRect(QPoint(middle-3*height,qMin(left.top(),right.top())),QPoint(middle+3*height,qMax(left.bottom(),right.bottom())+reach+2*empty+1)).intersected(image.rect());
 if(area.width()<height||!area.contains(QPoint(middle,area.top())))return false;
 const auto band=image.copy(area).convertToFormat(QImage::Format_ARGB32);
 const int w=band.width(),h=band.height(),centre=middle-area.left(),bottom=qMin(h-1,qMax(left.bottom(),right.bottom())-area.top()),half=(bottom+1+qMax(1,height/4))/2;
 if(bottom<half)return false;
 // The paper is the most common color in the words' own rows: a bar or a chip can end right below them.
 QHash<QRgb,int> colors;QRgb paper=0;int most=0;
 for(int y=0;y<h;++y){const auto* line=reinterpret_cast<const QRgb*>(band.constScanLine(y));for(int x=0;x<w;++x){if(qAlpha(line[x])!=255)return false;if(y>bottom)continue;if(const int n=++colors[line[x]];n>most){most=n;paper=line[x];}}}
 const auto off=[&](QRgb c){return std::array<int,3>{qRed(c)-qRed(paper),qGreen(c)-qGreen(paper),qBlue(c)-qBlue(paper)};};
 const auto size=[](const std::array<int,3>& v){return qMax(std::abs(v[0]),qMax(std::abs(v[1]),std::abs(v[2])));};
 // The text's color is the address's own, at the gap's right: a word before a link has another color. It is the mean of
 // the strong ink, since single pixels of thin letters can be tinted.
 const int from=qBound(0,right.left()-area.left(),w-1);
 int contrast=0;std::array<double,3> text{};
 const auto letters=[&](auto&& visit){for(int y=0;y<half;++y){const auto* line=reinterpret_cast<const QRgb*>(band.constScanLine(y));for(int x=from;x<w;++x)visit(off(line[x]));}};
 letters([&](const std::array<int,3>& v){contrast=qMax(contrast,size(v));});
 if(contrast<40)return false;
 letters([&](const std::array<int,3>& v){if(size(v)*2>contrast)for(int c=0;c<3;++c)text[c]+=v[c];});
 const auto ink=[&](int x,int y){return size(off(reinterpret_cast<const QRgb*>(band.constScanLine(y))[x]));};
 // Ink in the text's color: a spelling line crosses an underscore's own rows in another.
 const double length2=text[0]*text[0]+text[1]*text[1]+text[2]*text[2];
 QList<bool> own(w*h,false);
 for(int y=half;y<h;++y){const auto* line=reinterpret_cast<const QRgb*>(band.constScanLine(y));for(int x=0;x<w;++x){
  const auto v=off(line[x]);if(size(v)*5<contrast*2)continue;
  const double dot=v[0]*text[0]+v[1]*text[1]+v[2]*text[2],square=double(v[0])*v[0]+double(v[1])*v[1]+double(v[2])*v[2];
  own[y*w+x]=dot>0.92*std::sqrt(square*length2);}}
 // An underscore stands just below the letters' feet, where only tails (g, p, y) reach. The feet are the lowest row of the
 // words that is nearly as full as the fullest (an underline or a border there leaves nothing below to find).
 QList<int> filled(h,0);for(int y=half;y<h;++y)for(int x=0;x<w;++x)filled[y]+=own.at(y*w+x);
 const int fullest=*std::max_element(filled.cbegin()+half,filled.cbegin()+bottom+1);
 if(fullest==0)return false;
 int foot=bottom;while(foot>half&&filled.at(foot)*10<fullest*7)--foot;
 for(int y=foot+1;y<h&&y<=foot+reach;++y){
  const auto solidAt=[&](int x,int row){return x>=0&&x<w&&own.at(row*w+x);};
  const auto solid=[&](int x){return solidAt(x,y);};
  // The stroke that crosses the gap's middle, or stands within a third of the line's height of it.
  int at=-1;for(int d=0;d<=height/3&&at<0;++d){if(solid(centre+d))at=centre+d;else if(solid(centre-d))at=centre-d;}
  if(at<0)continue;
  int a=at,b=at;while(solid(a-1))--a;while(solid(b+1))++b;
  const int length=b-a+1;
  if(length*100<22*height||length*100>75*height||a==0||b==w-1||(filled.at(y)-length)*3>fullest*2)continue;
  // Nothing above its middle half, from the top of the small letters down.
  bool clear=true;const int quarter=length/4;
  for(int x=a+quarter;clear&&x<=b-quarter;++x)for(int q=half/2;clear&&q<y-1;++q)clear=ink(x,q)*4<contrast;
  // Nor below it, up to the end of a bar: a letter of the next line has its stem there ("T").
  const auto level=[&](int row){for(int x=a+quarter;x<=b-quarter;++x)if(!solidAt(x,row))return false;return true;};
  int under=y;while(under<h&&level(under))++under;
  for(int q=under;clear&&q<h&&q<=under+empty&&filled.at(q)*10<w*9;++q)for(int x=a+quarter;clear&&x<=b-quarter;++x)clear=!own.at(q*w+x);
  if(clear)return true;
 }
 return false;
}
}
// One box per visual row of the match, as find groups rows (centres within
// half the median word height), never by the recognizer's line id: a match
// that spans two rows makes two marks, so nothing between them is covered.
QList<MarkBox> markBoxes(const QList<RecognizedWord>& candidates,const Match& match,const QRect& bounds,const QImage& image) {
 struct Piece {int word=0;QRect rect;bool cutLeft=false,cutRight=false;};
 QHash<int,QList<WordSpan>> byWord;
 for(const auto& sp:match.spans)byWord[sp.word].append(sp);
 QList<Piece> pieces;
 for(const int index:match.words){
  if(index<0||index>=candidates.size())continue;
  const auto it=byWord.constFind(index);
  if(it==byWord.cend()){pieces.append({index,candidates.at(index).rect,false,false});continue;}
  auto spans=it.value();
  std::sort(spans.begin(),spans.end(),[](const WordSpan& a,const WordSpan& b){return a.from<b.from;});
  const int len=int(candidates.at(index).text.size());
  for(const auto& sp:std::as_const(spans)){
   const int from=std::clamp(sp.from,0,len),to=std::clamp(sp.to,from,len);
   if(from>=to)continue;
   pieces.append({index,subWordRect(candidates.at(index),from,to),from>0,to<len});
  }
 }
 // #1911: neighbours come from the words the match was found among.
 const MatchView view(candidates,match);
 std::stable_sort(pieces.begin(),pieces.end(),[](const Piece& a,const Piece& b){return a.rect.center().y()<b.rect.center().y();});
 QList<int> heights;for(const auto& p:pieces)heights.append(p.rect.height());std::sort(heights.begin(),heights.end());
 const double tolerance=qMax(2.0,heights.isEmpty()?2.0:heights.at(heights.size()/2)*0.5);
 // whole: the visual row's box, whose padded height every run keeps; inner: the run's sides that
 // face another run of the same row; cut: sub-word edges inside a partially covered word (#3779).
 struct Row {QRect box;double centre=0;int count=0;int first=-1;int last=-1;QList<Piece> members;QRect whole;bool innerLeft=false,innerRight=false,cutLeft=false,cutRight=false;};
 QList<Row> grouped;
 for(const auto& p:pieces){
  const double y=p.rect.center().y();
  if(grouped.isEmpty()||std::abs(y-grouped.last().centre)>tolerance)grouped.append(Row{});
  auto& row=grouped.last();++row.count;row.centre+=(y-row.centre)/row.count;row.members.append(p);
 }
 // #1846: a row's matched words more than three line heights apart are in separate columns (two
 // windows side by side, a table), so each run of them gets a mark of its own and the space
 // between the columns stays readable. Words inside a token, a number or a sentence are never that
 // far apart.
 QList<Row> rows;
 for(auto row:std::as_const(grouped)){
  for(const auto& p:std::as_const(row.members))row.whole=row.whole.united(p.rect);
  std::stable_sort(row.members.begin(),row.members.end(),[](const Piece& a,const Piece& b){return a.rect.left()<b.rect.left();});
  QList<int> rowHeights;for(const auto& p:std::as_const(row.members))rowHeights.append(p.rect.height());std::sort(rowHeights.begin(),rowHeights.end());
  const int column=3*qMax(1,rowHeights.at(rowHeights.size()/2));
  // #2825: a hole recognition left in a key is covered with it, unless a word outside the match stands there.
  const auto hole=[&](const QRect& left,const QRect& right){
   if(match.category!=QLatin1String("key")||!inkAcross(image,left,right))return false;
   for(qsizetype i=0;i<candidates.size();++i){const auto& other=candidates.at(i).rect;if(!match.words.contains(int(i))&&std::abs(other.center().y()-row.centre)<=tolerance&&other.right()>left.right()&&other.left()<right.left()&&view.sees(candidates.at(i)))return false;}
   return true;
  };
  Row part;part.centre=row.centre;part.whole=row.whole;int reached=0;QRect previous;bool prevCutRight=false;
  for(const auto& p:std::as_const(row.members)){
   const auto& rect=p.rect;
   const bool splitBySpan=part.first>=0&&(prevCutRight||p.cutLeft);
   const bool splitByCol=part.first>=0&&!splitBySpan&&rect.left()-reached>column&&!hole(previous,rect);
   if(splitBySpan||splitByCol){
    if(splitByCol)part.innerRight=true;
    rows.append(part);
    part=Row{};part.centre=row.centre;part.whole=row.whole;
    if(splitByCol)part.innerLeft=true;
   }
   const bool firstInPart=part.count==0;
   const bool newLeft=firstInPart||rect.left()<part.box.left();
   const bool newRight=firstInPart||rect.right()>reached;
   part.box=part.box.united(rect);++part.count;
   if(newLeft){part.first=p.word;part.cutLeft=p.cutLeft;}
   if(newRight){part.last=p.word;part.cutRight=p.cutRight;}
   if(firstInPart||rect.right()>=reached)previous=rect;
   reached=qMax(firstInPart?rect.right():reached,rect.right());
   prevCutRight=p.cutRight;
  }
  rows.append(part);
 }
 // A word's glyph width from its own box: the row's span would count the
 // gaps between words as characters (#1838).
 const auto glyph=[&](int w){
  const auto& word=candidates.at(w);
  const auto characters=std::count_if(word.text.cbegin(),word.text.cend(),[](QChar c){return !c.isLowSurrogate()&&!c.isSpace();});
  return double(word.rect.width())/double(qMax<qsizetype>(1,characters));
 };
 QList<MarkBox> out;
 // A quarter of the line height above and below; beside it, one and a half
 // of the edge word's glyphs, since a recognized box can stop a whole glyph
 // short of the first or last character (measured: 7 px at 13 px type). On a
 // side with another word on the row that is not part of the match, the
 // margin ends where reach() says, so that word stays readable; it never cuts
 // into the matched words' own box.
 for(const auto& row:std::as_const(rows)){
  const auto& box=row.box;const int pad=qMax(1,(row.whole.height()+3)/4);
  const double before=glyph(row.first),after=glyph(row.last);
  int left=row.cutLeft?qMax(candidates.at(row.first).rect.left(),box.left()-int(std::ceil(before*1.25))):box.left()-qMax(pad,int(std::ceil(before*1.5)));
  int right=row.cutRight?qMin(candidates.at(row.last).rect.right(),box.right()+int(std::ceil(after*1.25))):box.right()+qMax(pad,int(std::ceil(after*1.5)));
  std::optional<QRect> leftNeighbour,rightNeighbour;
  for(qsizetype i=0;i<candidates.size();++i){
   // #1911: only words of the match's own read; the other reading of the line overlaps it.
   if(match.words.contains(int(i)))continue;
   const auto& other=candidates.at(i).rect;
   if(other.isEmpty()||std::abs(other.center().y()-row.centre)>tolerance||!view.sees(candidates.at(i)))continue;
   // Only a word the margin, plus a glyph for the boxes' error, could reach.
   if(!row.cutLeft&&other.right()<box.left()&&other.right()>=left-int(std::ceil(before))){if(!leftNeighbour||other.right()>leftNeighbour->right())leftNeighbour=other;}
   else if(!row.cutRight&&other.left()>box.right()&&other.left()<=right+int(std::ceil(after))){if(!rightNeighbour||other.left()<rightNeighbour->left())rightNeighbour=other;}
  }
  // A side split off from the rest of its row keeps the whole margin (#1846): the neighbour test
  // was measured on row ends, and a word there may be matched ink the box missed.
  // The scan covers the run's width and the whole row's height, as the mark does.
  const QRect scan(QPoint(box.left(),row.whole.top()),QPoint(box.right(),row.whole.bottom()));
  if(leftNeighbour&&!row.innerLeft&&!row.cutLeft)if(const auto limit=reach(image,scan,*leftNeighbour,-1,before,pad))left=qMax(left,*limit);
  if(rightNeighbour&&!row.innerRight&&!row.cutRight)if(const auto limit=reach(image,scan,*rightNeighbour,1,after,pad))right=qMin(right,*limit);
  // A neighbour joined to the match by a dropped dot (joined()) is covered with it, and so is the
  // next one it joins; from the last, the margin and reach() go on as above. The side's edge only
  // ever moves outward.
  QRect rowBox=row.whole;
  for(const int dir:{-1,1}){
   if(dir<0?(row.innerLeft||row.cutLeft):(row.innerRight||row.cutRight))continue;
   QSet<int> taken;int edgeWord=dir<0?row.first:row.last;QRect grown=box;
   for(;;){
    const double g=glyph(edgeWord);const int margin=qMax(pad,int(std::ceil(g*1.5)));
    int nearest=-1;
    for(qsizetype i=0;i<candidates.size();++i){
     if(match.words.contains(int(i))||taken.contains(int(i)))continue;
     const auto& other=candidates.at(i).rect;
     if(other.isEmpty()||std::abs(other.center().y()-row.centre)>tolerance||!view.sees(candidates.at(i)))continue;
     const QRect best=nearest<0?other:candidates.at(nearest).rect;
     if(dir<0&&other.right()<grown.left()&&other.right()>=grown.left()-margin-int(std::ceil(g))&&other.right()>=best.right())nearest=int(i);
     if(dir>0&&other.left()>grown.right()&&other.left()<=grown.right()+margin+int(std::ceil(g))&&other.left()<=best.left())nearest=int(i);
    }
    const QRect scanned(QPoint(grown.left(),rowBox.top()),QPoint(grown.right(),rowBox.bottom()));
    // Only an address's first part holds an underscore, so only to its left.
    static const QRegularExpression name(QStringLiteral("^[(<\"'\\x{201c}]?(?:mailto:)?[\\p{L}\\p{N}][\\p{L}\\p{M}\\p{N}._%+-]*$"));
    static const QRegularExpression rest(QStringLiteral("^[\\p{L}\\p{M}\\p{N}._%+-]+(?:@|$)"));
    const bool underscore=nearest>=0&&dir<0&&match.category==QLatin1String("email")&&rest.match(candidates.at(edgeWord).text).hasMatch()&&name.match(candidates.at(nearest).text).hasMatch()&&underscored(image,candidates.at(nearest).rect,candidates.at(edgeWord).rect);
    if(nearest>=0&&(underscore||joined(image,scanned,candidates.at(nearest).rect,dir,g,pad))){
     grown=grown.united(candidates.at(nearest).rect);rowBox=rowBox.united(candidates.at(nearest).rect);taken.insert(nearest);edgeWord=nearest;continue;
    }
    if(taken.isEmpty())break;
    int edge=dir<0?grown.left()-margin:grown.right()+margin;
    if(nearest>=0)if(const auto limit=reach(image,scanned,candidates.at(nearest).rect,dir,g,pad))edge=dir<0?qMax(edge,*limit):qMin(edge,*limit);
    if(dir<0)left=qMin(left,edge);else right=qMax(right,edge);
    break;
   }
  }
  const auto mark=QRect(QPoint(left,rowBox.top()-pad),QPoint(right,rowBox.bottom()+pad)).intersected(bounds);if(!mark.isEmpty())out.append({mark,box});
 }
 return out;
}
QList<QRect> marks(const QList<RecognizedWord>& candidates,const Match& match,const QRect& bounds,const QImage& image) {
 QList<QRect> out;for(const auto& box:markBoxes(candidates,match,bounds,image))out.append(box.mark);
 return out;
}
}
