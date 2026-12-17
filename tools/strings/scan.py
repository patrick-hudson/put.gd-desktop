#!/usr/bin/env python3
"""Find the string literals put.gd ships and say what each one is.

Every literal gets a category:

  user     a person reads it: windows, tray, notifications, dialogs, file managers
  message  Error.message or status prose from the resident, core, workers or adapters
  cli      putgd-cli output
  agent    text the MCP helper returns
  review   prose whose sink the rules can't place
  log      written only to a log; stays English and out of the catalog
  ident    codes, keys, paths, SQL, regex, CSS, D-Bus names, URLs, flags
  name     a product or brand name on its own
  dev      test and diagnostic helpers

user, message, cli, agent and review are candidates for human review. Log calls
are classified by the function they go through, never by their text.

  python3 tools/strings/scan.py              counts by category and area
  python3 tools/strings/scan.py --prose      every prose literal, file:line<TAB>category<TAB>text
  python3 tools/strings/scan.py --json F     every literal, as JSON
"""
import argparse
import ast
import bisect
import hashlib
import json
import re
import sys
from collections import Counter
from dataclasses import asdict, dataclass
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
# A folder, or one file: packaging/install.sh.in is the template install.sh is made from (substitute.py).
SCANNED = ("src", "integrations", "tools/mcp/share_mcp", "packaging/linux", "packaging/appimage", "packaging/install.sh.in")
SKIPPED = ("src/ocr/ort/", "src/core/qrcodegen/", "src/filemanager/caja-api.h", "src/filemanager/nautilus-api.h",
           "src/app/file-manager-legacy/", "src/encrypt/viewers/", "tools/mcp/share_mcp/strings.py")
PROSE = frozenset({"user", "message", "cli", "agent", "review"})

UI_SINKS = frozenset("""setText setToolTip setWindowTitle setPlaceholderText setStatusTip setWhatsThis addAction addItem
addItems setTabText addTab insertTab insertItem setHeaderLabels setHorizontalHeaderLabels setVerticalHeaderLabels QLabel
QPushButton QCheckBox QRadioButton QGroupBox QAction QMenu QToolButton setTitle setAccessibleName setAccessibleDescription
information warning question critical about showMessage setInformativeText setDetailedText setLabelText
setCancelButtonText setOkButtonText setSuffix setPrefix setSpecialValueText addRow addButton setButtonText setTextValue
getText getItem getOpenFileName getSaveFileName getExistingDirectory setNameFilter setNameFilters setPlainText setHtml
setMarkdown announce Banner card feedback header helpButton label setRevealActionName setRevealText setRevealTitle
settingLabel settingRow success toolButton tooltipText warningLabel notify notifyMessage showNotification setToolTipText
setStatus setEmptyText setNotice setHint setCaption setHeading setSubtitle setDescription setMessage setHeadline
setBody""".split())
IDENT_SINKS = frozenset("""setObjectName objectName findChild findChildren setProperty property contains value insert
remove take startsWith endsWith compare indexOf lastIndexOf fromJson toJson QJsonValue setValue beginGroup QSettings
QDBusInterface createMethodCall QDBusMessage setEnvironment QProcess start setProgram setArguments QRegularExpression
QUrl QDir QFile QFileInfo setStyleSheet qputenv qgetenv getenv setenv open QLibrary resolve setOrganizationName
setApplicationName setDesktopFileName setApplicationDisplayName QMimeData setData hasFormat data mimeData QIcon fromTheme
QSqlQuery prepare exec bindValue addBindValue QKeySequence fromString QColor setFamily QFont""".split())
# Calls that only wrap a literal: the sink is the call around them.
WRAPPERS = frozenset("""QStringLiteral QLatin1String QLatin1StringView QString QByteArrayLiteral QByteArray u8 tr
translate fromUtf8 fromLatin1 QStringView""".split())
# Sinks whose text can't be prose even when it has spaces.
CODE_SINKS = frozenset("setStyleSheet QRegularExpression prepare exec QSqlQuery createMethodCall QDBusInterface".split())
NAMES = frozenset("""put.gd|Proton Drive|Google Drive|Dropbox|Amazon S3|S3|Backblaze B2|B2|Cloudflare R2|R2|Google Cloud
Storage|Nextcloud|WebDAV|SFTP|Catbox|Litterbox|Uguu|Imgur|0x0.st|GNOME|KDE|Plasma|Cinnamon|Budgie|Hyprland|KWin|Mutter
|X11|Wayland|PipeWire|Tesseract|PaddleOCR|QR Code|Aztec|Data Matrix|PDF417|MaxiCode|EAN-13|EAN-8|UPC-A|UPC-E|Code 128
|Code 39|Code 93|Codabar|ITF|DataBar|DataBar Expanded|DataBar Limited|Micro QR Code|rMQR Code|DX Film Edge|Nautilus
|Dolphin|Nemo|Caja|Thunar|Peony|Firefox|Chromium|Google Chrome|MP4|WebM|GIF|PNG|JPEG|WebP|AVIF|H.264|VP9|AV1|Opus
|AAC""".replace("\n", "").split("|"))
HTTP_WORDS = frozenset("""Authorization Bearer Accept Range Location Host Basic Get Response Headers Body Arguments
Parameters Data Escape Tab Return Insert Delete Home End Down Left Right Ctrl Alt Shift Meta Print Menu Deepin
Enlightenment Unity Pantheon Titlebar Bytes Blocksize Filename Length""".split())

QT_LOG = r"qC?(?:Info|Warning|Debug|Critical|Fatal)"
CPP_LOG = re.compile(r"\b(?:" + QT_LOG + r"|(?:\w+::)*(?:logLine|appendLog|writeLog|debugLog|regionDebugLog)"
                     r"|(?:putgd::)?logging::(?:debug|info|warning|error|write)|g_message|g_warning|g_debug|g_printerr|g_critical)\b")
QT_STREAM = re.compile(r"(?:\s*\.\w+\(\))*\s*<<")
UNIT_FORMAT = re.compile(r"(?:%L?(?:\d+|n)|%\{\w+\}|%[diuf]|\d+(?:\.\d+)?)\s*[A-Za-z]")
CPP_CLI = re.compile(r"\b(?:std::cout|std::cerr|fprintf\s*\(\s*stderr|fputs|printf|QTextStream|out\(\)|err\(\)|printLine|writeOut|writeErr|usage)\b")
ERROR_VALUE = re.compile(r"\b(?:Error\s*[{(]|error\s*=\s*\{|problem\s*=\s*\{|return\s*\{\s*(?:QStringLiteral\()?\"[a-z][a-z0-9_]+\")|\b(?:message|reason|detail|why|problem|failure|error|hint|status|summary|text|label|title|body|note)\b\s*[=:]")
JS_LOG = re.compile(r"\b(?:console\.\w+|log|logError|debug)\s*\($")
WORD = re.compile(r"[A-Za-z][a-z]+(?:'[a-z]+)?")
IDENT_TEXT = [
    (re.compile(r"^\s*(?:SELECT|INSERT|UPDATE|DELETE|CREATE|PRAGMA|ALTER|DROP|WITH|BEGIN|COMMIT)\b.*\b(?:FROM|INTO|TABLE|SET|WHERE|INDEX|VALUES|TRANSACTION|DISTINCT)\b|^\s*(?:PRAGMA|BEGIN|COMMIT|ROLLBACK)\b", re.S), "sql"),
    (re.compile(r"^\s*[A-Za-z#.*\[\]:\- ,>]+\s*\{\s*[a-z-]+\s*:|\b(?:background|border|padding|margin|color|font)[-a-z]*\s*:\s*[^\s;]+;?"), "css"),
    (re.compile(r"\(\?[imsx:!=<]|\\[sdwbSDWB]|\[\^|\[a-z|\[A-Z|\\\.|\.\*|\.\+"), "regex"),
    (re.compile(r"^(?:https?|file|ftp|wss?|dbus|portal)://\S*$|^[\w.-]+\.(?:com|org|net|io|gd)(?:/\S*)?$"), "url"),
    (re.compile(r"^[\w.+-]+/[\w.+-]+$"), "mime or path"),
    (re.compile(r"^--?[a-z][\w-]*=?$"), "command-line flag"),
]


@dataclass(frozen=True)
class Literal:
    file: str
    line: int
    text: str
    kind: str
    category: str
    reason: str
    call: str = ""

    @property
    def sha1(self):
        return hashlib.sha1(self.text.encode()).hexdigest()

    @property
    def prose(self):
        return self.category in PROSE


def area_of(path):
    for prefix, name in (("src/ui/", "ui"), ("src/editor/", "editor"), ("src/record/", "record"), ("src/app/", "resident"),
                         ("src/main.cpp", "resident"), ("src/core/", "core"), ("src/storage/", "storage"), ("src/cli/", "cli"),
                         ("src/client/", "client"), ("src/platform/", "platform"), ("src/capture/", "capture"),
                         ("src/ocr/", "ocr"), ("src/encrypt/", "encrypt"), ("src/secrets/", "secrets"), ("src/ipc/", "ipc"),
                         ("src/filemanager/", "filemanager"), ("tools/mcp/", "mcp"), ("integrations/gnome/", "gnome"),
                         ("packaging/", "packaging")):
        if path.startswith(prefix):
            return name
    return "other"


# The catalog's areas: one file each, src/strings/en/<area>.toml, and one header,
# putgd/strings/<area>.h. catalog_area() places a source file in one of them.
CATALOG_AREAS = ("cli", "core", "editor", "encrypt", "filemanager", "gnome", "history", "mcp", "packaging", "platform",
                 "record", "resident", "settings", "storage", "tray", "ui")
_UI_AREAS = (
    ("settings", re.compile(r"Settings\w*|\w+Panel|ErrorLogPage|ShortcutEditor|ShortcutKeyboard|PreferenceRows"
                            r"|PortalSettings|AccountName|PanelTone")),
    ("history", re.compile(r"History\w*|OtherUploadsCard|ActivityStrip")),
    ("tray", re.compile(r"Tray\w*|NativeTray")),
    ("editor", re.compile(r"EditorWindow|EditorText|ImageEditor|BlurRadius|QuickRedactRunner|QuickBackend")),
)
_DIR_AREAS = (("src/editor/", "editor"), ("src/record/", "record"), ("src/app/", "resident"), ("src/main.cpp", "resident"),
              ("src/ipc/", "resident"), ("src/core/", "core"), ("src/secrets/", "core"), ("src/ocr/", "core"),
              ("src/storage/", "storage"), ("src/cli/", "cli"), ("src/client/", "cli"), ("src/platform/", "platform"),
              ("src/capture/", "platform"), ("src/encrypt/", "encrypt"), ("src/filemanager/", "filemanager"),
              ("tools/mcp/", "mcp"), ("integrations/gnome/", "gnome"), ("packaging/", "packaging"))


def catalog_area(path):
    """The catalog area a source file's strings go to; every shipped file has one."""
    if path.startswith("src/ui/"):
        stem = Path(path).name.split(".")[0]
        for area, pattern in _UI_AREAS:
            if pattern.fullmatch(stem):
                return area
        return "ui"
    for prefix, area in _DIR_AREAS:
        if path.startswith(prefix):
            return area
    return "core"


# ---------------------------------------------------------------- C and C++

def lex_cpp(src):
    """(offset, line, text, raw, end, call, logged) for each literal, adjacent literals joined. call
    is the function whose argument it is, past any wrapper, or '' inside a brace list or at
    statement level. logged covers log call arguments and Qt logging streams."""
    stack, out = [], []
    stream_depth = None
    i, n, line = 0, len(src), 1
    while i < n:
        c = src[i]
        if c == "\n":
            line += 1
            i += 1
        elif src.startswith("//", i):
            j = src.find("\n", i)
            i = n if j < 0 else j
        elif src.startswith("/*", i):
            j = src.find("*/", i + 2)
            j = n if j < 0 else j + 2
            line += src.count("\n", i, j)
            i = j
        elif c == "'" and not (i and src[i - 1].isalnum()):
            j = i + 1
            while j < n and src[j] != "'":
                j += 2 if src[j] == "\\" else 1
            i = j + 1
        elif c in "(){};,":
            # A Qt stream extends to the next separator at its own depth.
            # Commas inside arguments, quoted text and comments do not end it.
            if stream_depth is not None and len(stack) <= stream_depth and c in ",;)}":
                stream_depth = None
            if c in "({":
                k = i
                while k and src[k - 1] in " \t\n":
                    k -= 1
                m = re.search(r"([A-Za-z_][A-Za-z0-9_:]*)$", src[max(0, k - 80):k])
                stack.append((c, m.group(1).split("::")[-1] if m else "", m.group(1) if m else ""))
            elif c in ")}":
                while stack and stack[-1][0] != ("(" if c == ")" else "{"):
                    stack.pop()
                if stack:
                    _, name, _ = stack.pop()
                    if c == ")" and re.fullmatch(QT_LOG, name) and QT_STREAM.match(src, i + 1):
                        stream_depth = len(stack)
            i += 1
        else:
            raw = re.match(r'(?:u8|u|U|L)?R"([^()\\ ]{0,16})\(', src[i:i + 24]) if c in 'uULR' else None
            if raw and not (i and (src[i - 1].isalnum() or src[i - 1] == "_")):
                delimiter = ")" + raw.group(1) + '"'
                start = i + raw.end()
                j = src.find(delimiter, start)
                j = n if j < 0 else j
                out.append([i, line, src[start:j], True, j + len(delimiter), _call(stack), stream_depth is not None or _logged(stack)])
                line += src.count("\n", i, j)
                i = j + len(delimiter)
            elif c == '"':
                j, buf = i + 1, []
                while j < n and src[j] != '"' and src[j] != "\n":
                    if src[j] == "\\" and j + 1 < n:
                        buf.append({"n": "\n", "t": "\t", '"': '"', "\\": "\\", "'": "'"}.get(src[j + 1], "\\" + src[j + 1]))
                        j += 2
                    else:
                        buf.append(src[j])
                        j += 1
                text = "".join(buf)
                if out and not out[-1][3] and not src[out[-1][4]:i].strip():
                    out[-1][2] += text
                    out[-1][4] = j + 1
                else:
                    out.append([i, line, text, False, j + 1, _call(stack), stream_depth is not None or _logged(stack)])
                i = j + 1
            else:
                i += 1
    return [tuple(x) for x in out]


def _call(stack):
    for kind, name, _ in reversed(stack):
        if kind == "{":
            return ""
        if name not in WRAPPERS:
            return name
    return ""


def _logged(stack):
    return any(kind == "(" and CPP_LOG.fullmatch(full) for kind, _, full in stack)


def _single_token(text):
    return not re.search(r"\s", text.strip())


def classify_cpp(path, src, off, text, end, call, logged=False):
    area = area_of(path)
    statement_start = max(src.rfind(";", 0, off), src.rfind("}", 0, off), off - 1500) + 1
    before = src[statement_start:off]
    after_end = src.find(";", end)
    statement = before + src[off:(len(src) if after_end < 0 else min(after_end, end + 600))]
    words = WORD.findall(text)
    stripped = text.strip()
    if logged:
        return "log", "log call"
    if re.search(r"#define\s+\w*(?:LABEL|TIP|TITLE|TEXT)\w*\s*$", src[max(0, off - 80):off]):
        return "user", "label macro"
    if stripped in NAMES:
        return "name", "product or brand name"
    if re.search(r"-check\.(?:c|cpp)$", path):
        return "dev", "test or diagnostic helper"
    prose = len(words) >= 2 and not _single_token(text)
    if call in IDENT_SINKS and (not prose or call in CODE_SINKS):
        return "ident", "identifier sink " + call
    for pattern, why in IDENT_TEXT:
        if pattern.search(text) and not (why == "regex" and len(words) >= 4 and not re.search(r"\\[sdw]|\(\?", text)):
            if why == "css" and len(words) >= 6 and "{" not in text:
                break
            return "ident", why
    if call in UI_SINKS and re.search(r"<[a-z][^>]*>[^<]*[A-Za-z]{2,}", text):
        return "user", "markup with words in UI sink " + call
    if call == "setSuffix" and re.fullmatch(r"[A-Za-z]", stripped):
        return "user", "unit suffix"
    if (len(words) < 2 and not re.search(r"[A-Za-z]{2,}", text)
            and not re.fullmatch(r"0x|%[0-9a-fA-F]{2}", stripped)
            and (UNIT_FORMAT.fullmatch(stripped) or
                 (re.fullmatch(r"\s+[A-Za-z]", text) and before.rstrip().endswith("+")))):
        return ("user" if call in UI_SINKS else "review"), "number with single-letter unit"
    if _single_token(text):
        prose_kind = "user" if area in ("ui", "editor", "record", "platform", "capture") else "message"
        # A manual plural: the suffix a count picks, as in n == 1 ? "" : "s".
        if re.fullmatch(r"[a-z]{1,3}", stripped) and re.search(r"(?:[!=]=|>)\s*1\s*\)?\s*\?\s*(?:(?:QStringLiteral|QLatin1String|QString)\s*\(\s*)?(?:\"\"\s*\)?\s*:\s*(?:(?:QStringLiteral|QLatin1String)\s*\(\s*)?)?$", before):
            return prose_kind, "manual plural suffix"
        # A word fragment glued into a sentence: " selected" after a title, " file" before a plural suffix.
        if (re.fullmatch(r"\s+[A-Za-z][a-z]+(?:'[a-z]+)?[.,:]?\s*|[A-Za-z][a-z]+(?:'[a-z]+)?[.,:]?\s+", text) and call not in IDENT_SINKS
                and (before.rstrip().endswith(("+", "?", ":")) or re.match(r"\s*\)?\s*\+", src[end:end + 40]))
                and (call in UI_SINKS or re.search(r"strings::\w+::|\bset[A-Z]\w*\(|\berror\w*\s*=|(?:[!=]=|>)\s*1\s*\?", statement))):
            return prose_kind, "word fragment glued into a sentence"
        if call == "arg" and re.fullmatch(r"\s*[A-Za-z][a-z]+(?:'[a-z]+)?[.,]?\s*", text):
            return "user", "word passed to .arg()"
        if re.fullmatch(r"[A-Z][a-z]+[.…:]?|[A-Z][a-z]+(?:-[a-z]+)?|OK|[A-Z][a-z]*\.{3}|…", stripped) and (call in UI_SINKS or area in ("ui", "editor", "record")):
            return ("user" if call in UI_SINKS else "review"), "capitalised word" + (" in " + call if call else "")
        if call in UI_SINKS and re.search(r"[A-Za-z]{2,}", text) and not re.search(r"[_/=<>{}]|^[a-z]+[A-Z]", text):
            return "user", "word in UI sink " + call
        if re.fullmatch(r"[A-Z][a-z]+[.…:]? ?", text) and call not in IDENT_SINKS and text not in HTTP_WORDS:
            return "review", "capitalised word outside UI files"
        return "ident", "no whitespace"
    if len(words) < 2 and not re.search(r"[A-Za-z]{2,}", text):
        return "ident", "no words"
    if call == "arg" and re.fullmatch(r"\s*[A-Za-z][a-z]+(?: [a-z]+){0,2}\s*", text):
        return "user", "words passed to .arg()"
    if re.fullmatch(r"[\w.:/%\- ]+", stripped) and re.search(r"[_/]|\b[a-z]+[A-Z]", stripped) and not re.search(r"\b[A-Za-z][a-z]+ [a-z]+ [a-z]+\b", stripped):
        return "ident", "identifier list"
    if area == "cli":
        return "cli", "CLI output"
    if CPP_CLI.search(statement):
        return "message", "printed"
    if call in UI_SINKS:
        return "user", "UI sink " + call
    if ERROR_VALUE.search(statement):
        return ("user" if area in ("ui", "editor", "record") else "message"), "error or message value"
    if area in ("ui", "editor", "record", "platform", "capture"):
        return "user", "prose in " + area
    if area in ("resident", "core", "storage", "client", "ocr", "encrypt", "secrets", "ipc", "filemanager"):
        return "message", "prose in " + area
    return "review", "prose, sink unknown"


# ---------------------------------------------------------------- JavaScript, shell, Python

_REGEX_BEFORE = set("(,=:[!&|?{};+-*%<>~^")


def lex_js(src):
    """(offset, line, text, statement-so-far) for each string and template literal. A template's
    text has each ${...} as ${}; the strings and templates inside a substitution come out too."""
    out, newlines = [], [m.start() for m in re.finditer("\n", src)]

    def literal(i, quote):
        j, buf, n = i + 1, [], len(src)
        while j < n and src[j] != quote:
            if src[j] == "\\":
                buf.append(src[j:j + 2])
                j += 2
            elif quote == "`" and src.startswith("${", j):
                buf.append("${}")
                j = code(j + 2, "}")
            else:
                buf.append(src[j])
                j += 1
        out.append((i, bisect.bisect_left(newlines, i) + 1, "".join(buf), src[src.rfind("\n", 0, i) + 1:i]))
        return j + 1

    def code(i, stop=None):
        n, depth, last = len(src), 0, "("
        while i < n:
            c = src[i]
            if stop and c == "}" and depth == 0:
                return i + 1
            if src.startswith("//", i):
                j = src.find("\n", i)
                i = n if j < 0 else j
                continue
            if src.startswith("/*", i):
                j = src.find("*/", i + 2)
                i = n if j < 0 else j + 2
                continue
            if c in "'\"`":
                i = literal(i, c)
                last = "a"
                continue
            if c == "/" and (last in _REGEX_BEFORE or re.search(r"\b(?:return|typeof|case)\s*$", src[max(0, i - 10):i])):
                j, klass = i + 1, False
                while j < n and src[j] != "\n" and (klass or src[j] != "/"):
                    if src[j] == "\\":
                        j += 1
                    elif src[j] == "[":
                        klass = True
                    elif src[j] == "]":
                        klass = False
                    j += 1
                i = j + 1
                last = "a"
                continue
            if c == "{":
                depth += 1
            elif c == "}":
                depth -= 1
            if not c.isspace():
                last = c
            i += 1
        return i

    code(0)
    return sorted(out)


def lex_sh(src):
    out, i, n = [], 0, len(src)
    newlines = [m.start() for m in re.finditer("\n", src)]
    while i < n:
        c = src[i]
        if c == "#" and (i == 0 or src[i - 1] in " \t\n;"):
            j = src.find("\n", i)
            i = n if j < 0 else j
        elif c == "\\":
            i += 2
        elif c in "'\"":
            j = i + 1
            while j < n and src[j] != c:
                j += 2 if c == '"' and src[j] == "\\" else 1
            out.append((i, bisect.bisect_left(newlines, i) + 1, src[i + 1:j], src[src.rfind("\n", 0, i) + 1:i]))
            i = j + 1
        else:
            i += 1
    return out


def lex_py(src):
    """(line, text, log) for each str constant; f-string parts joined with {} for each value.
    Docstrings are left out. log is true inside a logger or logging call."""
    tree = ast.parse(src)
    docstrings, logged, out = set(), set(), []
    for node in ast.walk(tree):
        if isinstance(node, (ast.Module, ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)) and node.body:
            first = node.body[0]
            if isinstance(first, ast.Expr) and isinstance(first.value, ast.Constant) and isinstance(first.value.value, str):
                docstrings.add(id(first.value))
        if isinstance(node, ast.Call) and isinstance(node.func, ast.Attribute) and isinstance(node.func.value, ast.Name) \
                and node.func.value.id in ("logger", "logging", "log"):
            for inner in ast.walk(node):
                logged.add(id(inner))
    for node in ast.walk(tree):
        if isinstance(node, ast.JoinedStr):
            text = "".join(v.value if isinstance(v, ast.Constant) else "{}" for v in node.values)
            out.append((node.lineno, text, id(node) in logged))
            for value in node.values:
                docstrings.add(id(value))
        elif isinstance(node, ast.Constant) and isinstance(node.value, str) and id(node) not in docstrings:
            out.append((node.lineno, node.value, id(node) in logged))
    return sorted(out, key=lambda x: x[0])


def classify_text(kind, text, statement, logged=False):
    words = WORD.findall(text)
    if logged or (kind == "js" and JS_LOG.search(statement.rstrip())):
        return "log", "log call"
    if kind == "js" and "${}" in text and WORD.search(text.replace("${}", " ")):
        return "user", "template with prose"
    # One branch of a condition, as in n === 1 ? 'file' : 'files'.
    if kind == "js" and re.fullmatch(r"[a-z]+(?: [a-z]+)*", text) and re.search(r"\?\s*(?:(['\"`])[^'\"`]*\1\s*:\s*)?$", statement):
        return "user", "word picked by a condition"
    # A shell consumer's catalog lookup: "$(putgd_str area.topic.name name=value)".
    if kind == "sh" and re.fullmatch(r"\$\(putgd_str [a-z0-9_.]+(?: [^()]*)?\)", text):
        return "ident", "catalog lookup"
    # Shell code passed as a string: a sh -c script, an awk program, a ${...} or $(...) expansion.
    if kind == "sh" and (re.fullmatch(r"\$\{[^{}]*\}|\$\([^()]*\)", text.strip())
                         or re.search(r"\$\d+\s*(?:[=!]=|!?~)|\{ *print\b|\bprint \$\d", text)
                         or ("\n" in text and re.search(r"(?m)^\s*(?:set -eu|if |then\b|fi\b|exit\b|\[ \")", text))):
        return "ident", "shell code"
    # A substituted template's marker, @'area.topic.name'@ or @"area.topic.name name=$value"@ (substitute.py).
    if kind == "sh" and re.fullmatch(r"[a-z][a-z0-9_]*(?:\.[a-z][a-z0-9_]*){2,}(?: [a-z0-9_]+=\S+)*", text):
        return "ident", "catalog marker"
    # A word set straight onto a widget: label.text = 'Saved', button.set_label('Retry').
    if kind == "js" and re.search(r"\.(?:text|label|title|accessible_name|tooltip_text)\s*=\s*$|\.set_(?:text|label|title|tooltip_text)\(\s*$",
                                  statement.rstrip()) and re.fullmatch(r"\s*[A-Za-z][a-z]+(?:'[a-z]+)?[.…!?]?\s*", text):
        return "user", "word set as widget text"
    if _single_token(text) and not re.fullmatch(r"[A-Z][a-z]+[.…]?", text.strip()):
        return "ident", "no whitespace"
    for pattern, why in IDENT_TEXT:
        if pattern.search(text) and len(words) < 4:
            return "ident", why
    if len(words) < 2 and not re.fullmatch(r"[A-Z][a-z]+[.…]?", text.strip()):
        return "ident", "no words"
    if kind == "py":
        return "agent", "MCP helper text"
    if kind == "js":
        return "user", "GNOME extension text"
    if re.search(r"\b(?:logger|>&2|printf|echo|host_refusal|kdialog|notify|die|note|warn)\b", statement):
        return "user", "shell message"
    return "review", "shell text"


# ---------------------------------------------------------------- driver

def scan_source(rel, src):
    """Every literal in one file, classified."""
    suffix = Path(rel).suffix
    rows = []
    if suffix in (".cpp", ".h", ".c", ".hpp"):
        for off, line, text, raw, end, call, logged in lex_cpp(src):
            category, why = classify_cpp(rel, src, off, text, end, call, logged)
            rows.append(Literal(rel, line, text, "cpp", category, why, call))
    elif suffix == ".js":
        for _, line, text, statement in lex_js(src):
            rows.append(Literal(rel, line, text, "js", *classify_text("js", text, statement)))
    elif suffix == ".py":
        for line, text, logged in lex_py(src):
            rows.append(Literal(rel, line, text, "py", *classify_text("py", text, "", logged)))
    elif suffix == ".sh" or Path(rel).name in ("AppRun", "install.sh.in"):
        for _, line, text, statement in lex_sh(src):
            rows.append(Literal(rel, line, text, "sh", *classify_text("sh", text, statement)))
    return rows


def files(root=ROOT, bases=SCANNED):
    for base in bases:
        top = Path(root) / base
        for path in ([top] if top.is_file() else sorted(top.rglob("*"))):
            rel = path.relative_to(root).as_posix()
            if path.is_file() and not rel.startswith(SKIPPED) and not rel.endswith("test_render.py"):
                yield rel, path


def scan(root=ROOT, bases=SCANNED):
    rows = []
    for rel, path in files(root, bases):
        try:
            src = path.read_text(encoding="utf-8")
        except UnicodeDecodeError:
            continue
        rows.extend(scan_source(rel, src))
    return rows


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--prose", action="store_true")
    parser.add_argument("--json", type=Path)
    args = parser.parse_args(argv)
    rows = scan()
    if args.json:
        args.json.write_text(json.dumps([asdict(r) | {"sha1": r.sha1} for r in rows], indent=1, ensure_ascii=False) + "\n")
    if args.prose:
        for r in rows:
            if r.prose:
                print(f"{r.file}:{r.line}\t{r.category}\t{r.text!r}")
        return 0
    print("literals", len(rows), dict(sorted(Counter(r.category for r in rows).items())))
    for (area, category), count in sorted(Counter((area_of(r.file), r.category) for r in rows if r.prose).items()):
        print(f"{area:12} {category:8} {count}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
