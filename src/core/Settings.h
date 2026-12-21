#pragma once
#include "CaptureStyle.h"
#include "Error.h"
#include <QHash>
#include <QJsonArray>
#include <QJsonObject>
#include <QStringList>
#include <functional>

namespace putgd {
using ProfileValidator = std::function<Error(const QString&, const QJsonObject&)>;
using CredentialValidator = std::function<Error(const QString&, const QJsonObject&)>;

struct ActionSettings {
    QString destination;
    QString profileId;
    QString shortcut;
    QString publicationMode="default";
};
struct ArchiveSettings {
    bool keepUploads = false;
    QString root;
    QHash<QString, QString> folders;
};
struct ResourceLimits {
    // "No limit" for the artifact byte limits: put.gd applies none of its own up
    // to the configuration's 1 TiB ceiling; free disk space and the destination's
    // maximum object size still apply at import.
    static constexpr qint64 unlimitedBytes = 1099511627776LL;
    int maxFiles = 100;
    int pendingOperations = 8;
    // Files transferring at once across every operation (#28); a multipart file uses one.
    int concurrentUploads = 3;
    qint64 maxFileBytes = 2147483648LL;
    qint64 maxBatchBytes = 2147483648LL;
    qint64 pendingArtifactBytes = 2147483648LL;
    qint64 pendingImageBytes = 67108864LL;
    qint64 clipboardTextBytes = 16777216LL;
    qint64 imagePixels = 100000000LL;
    qint64 imageBytes = 536870912LL;
    // Animated GIF/WebP exports: retained duration and output long edge.
    qint64 recordingAnimationSeconds = 60;
    int recordingAnimationEdge = 1280;
};
// naming.random* (Random names): a UUID, or a string of lowercase letters plus,
// when chosen, capitals and digits.
struct RandomNameSettings {
    QString style = "uuid"; // "uuid" or "string"
    int length = 12;
    bool uppercase = true;
    bool digits = true;
};
// Value type: an accepted operation receives its own immutable copy.
struct Settings {
    QJsonObject document;
    QHash<QString, ActionSettings> actions;
    QHash<QString, QJsonObject> profiles;
    ArchiveSettings archive;
    ResourceLimits limits;
    QString namingMode;
    QString collisionPolicy;
    RandomNameSettings randomName;
    QString fileTemplate = "{name}.{ext}";
    QString captureTemplate = "Screen-Capture-{yyyy}-{MM}-{dd}-{HH}-{mm}-{ss}.{ext}";
    QString imageTemplate = "Image-{yyyy}-{MM}-{dd}-{HH}-{mm}-{ss}.{ext}";
    QString textTemplate = "Text-{yyyy}-{MM}-{dd}-{HH}-{mm}-{ss}.{ext}";
    QString recordingTemplate = "Screen-Recording-{yyyy}-{MM}-{dd}-{HH}-{mm}-{ss}.{ext}";
    int failedArtifactDays = 7;
    int recentActivityLimit = 100;
    bool highResolutionPreviews = true;
    qint64 previewCacheBytes = 1073741824LL;
    bool keepHistoryThumbnails = true;
    int historyRetentionDays = 0; // zero means no automatic expiry
    // Persistent log retention (#74); omitted keys use these defaults.
    int logDays = 14;
    qint64 logBytes = 52428800LL;
    // Opt-in debug logging; the resident turns it off again after 24 hours.
    bool debugLogging = false;
    QString uploadClipboardBehavior = "each_link";
    // preferences.linkFormat (#2180): link (default), markdown or html, for automatic copies and Copy result.
    QString linkFormat = "link";
    // preferences.regionSelectionMode (#629): live (default) keeps the desktop
    // updating under the selector; screenshot_first freezes every monitor first.
    int scrollCaptureMaxHeight = 30000;
    // #1515: auto-scroll goes to the top first (auto-scroll only); a capture starts with auto-scroll on.
    bool scrollCaptureFromTop = false;
    bool scrollCaptureAutoScroll = false;
    QString mainCaptureAction = "region";
    QString regionSelectionMode = "live";
    // preferences.recordingFrameRate (#984): 30 (default) or 60 frames per
    // second for recordings that don't ask for a rate; the recorder may still
    // lower it while a recording runs when the machine can't keep up.
    int recordingFrameRate = 30;
    // preferences.captureDelaySeconds (#1363): 0 (default), 3, 5 or 10. The tray
    // and the dashboard start region, window, monitor and desktop captures, a
    // repeat and Capture region & edit after this delay; session requests name
    // their own. Shortcuts stay immediate unless captureDelayShortcuts is on.
    int captureDelaySeconds = 0;
    bool captureDelayShortcuts = false;
    // #1364: preferences.recordingMicrophone remembers the bar's microphone
    // toggle (off until the user turns it on); recordingMicrophoneDevice names
    // the input to open, empty for the system default; recordingClickHighlights
    // draws a ring at the pointer on each click, off by default.
    bool recordingMicrophone = false;
    QString recordingMicrophoneDevice;
    bool recordingClickHighlights = false;
    // preferences.appearance.theme (#60): system, dark or light.
    QString appearanceTheme = "system";
    bool notifications = true;
    bool launchAtLogin = false;
    // Read saved keychain credentials once when the resident starts; the
    // desktop keyring may show its own unlock prompt. Uploads never unlock.
    bool unlockCredentialsAtStartup = true;
    // preferences.updates (#293): a daily check for a newer version, on the
    // feed of this build's channel ("build") or a chosen one.
    bool checkForUpdates = true;
    QString updateChannel = "build";
    // preferences.updates.versionCount: the anonymous version count, once a
    // day, the version and five booleans (VersionCountService).
    bool sendVersionCount = true;
    // preferences.fileManagerFolders (#1105): a folder chosen in a file manager's
    // "Upload with put.gd" uploads as one .zip ("zip", default) or file by file ("files").
    QString fileManagerFolders = "zip";
    // preferences.fileManagerMenu (#1105): the AppImage's per-user menu entries;
    // DEB and RPM entries are system files and always on.
    bool fileManagerMenu = true;
    // preferences.commandLineTools (#2530): the AppImage's managed putgd and putgd-cli
    // shims in ~/.local/bin; native packages already install /usr/bin/putgd and putgd-cli.
    bool commandLineTools = true;
    // preferences.unhingedMode (#1937): heavy work (text recognition, recording
    // encode, video posters, History previews) uses every CPU instead of a share,
    // at normal priority. Memory guards stay, scaled to the RAM available. Off by default.
    bool unhingedMode = false;
    // Only an omitted choice permits fallback. Never persist the resolved engine.
    QString textRecognitionEngine = "paddle";
    QString recognitionEngine(bool paddleAvailable) const {
        return !paddleAvailable && !document["preferences"].toObject().contains("textRecognitionEngine")
            ? QStringLiteral("tesseract") : textRecognitionEngine;
    }
    // preferences.textRecognitionLanguages (#1428): up to three Tesseract language
    // identifiers for Copy text, in order. Empty: the desktop locale's language
    // when its data is installed, then English.
    QStringList textRecognitionLanguages;
    // preferences.quickRedactTerms and quickRedactPatterns (#1618): the words,
    // phrases and regular expressions Quick redact's "My redaction list" suggests
    // covering. Terms are trimmed and unique; both are empty by
    // default. Plain config like folder names, never logged or put in a diagnostics bundle.
    QStringList quickRedactTerms, quickRedactPatterns;
    // preferences.sensitiveTextCheck (#1804): before an image capture uploads,
    // recognize its text and ask first when it shows text of these Quick redact
    // categories. Off by default; the categories default to card, key and list.
    // #1820: each kind is off, warn (the prompt) or redact (covered automatically).
    // sensitiveTextCategories holds every kind not off, sensitiveTextCover the redact ones.
    bool sensitiveTextCheck = false;
    QStringList sensitiveTextCategories, sensitiveTextCover;
    // One kind's choice in a validated sensitiveTextCheck object: off, warn or redact.
    static QString sensitiveTextKind(const QJsonObject& check, const QString& category);
    static QStringList sensitiveTextCategoryNames(); // email, phone, ip, card, key, name, list
    static QStringList defaultSensitiveTextCategories(); // card, key, list
    // preferences.captureStyle (#1893): padding, a backdrop, rounded corners and a shadow
    // around still captures when they are exported. Off (and absent) by default.
    CaptureStyle captureStyle;
    // Most recent first; custom colors picked in the editor.
    static constexpr int maximumRecentColors = 6;
    QJsonObject annotationDefaults;
    QStringList editorRecentColors;

    static QJsonObject defaults();
    // maxFileBytes, maxBatchBytes and pendingArtifactBytes: each a byte count, "auto"
    // or null (no limit). Memory does not grow with file size (imports copy in 1 MiB
    // chunks and uploads stream), so "auto" sets no byte limit of put.gd's own; the
    // destination's maximum object size and the free-disk reserve bound every import.
    static QStringList artifactByteLimitKeys();
    // The resolved artifact byte limits, null for no limit.
    QJsonObject effectiveArtifactLimits() const;
    static QJsonObject developmentTemplate();
    static Error validate(const QJsonObject&, const ProfileValidator& = {}, const CredentialValidator& = {}, bool allowLegacyShortcuts = false);
    // Single-chord hotkey validation (recorder, Settings::validate and agents): rejects
    // malformed sequences, reserved keys (Tab, Backtab, Escape), modifier-only keys, and
    // bare or Shift-only keys other than F1-F24, Print, Pause, Scroll Lock and media keys.
    static Error validateShortcut(const QString& portable);
    static bool isBareOrShiftAllowedKey(Qt::Key key);
    static QJsonObject effectiveAction(const QJsonObject&, const QString&);
    static Settings fromValidated(const QJsonObject&);
    // Every output-routed sharing action, including the later optional "edit" action.
    static QStringList actionNames();
    // Everything the tray, the dashboard rail and a global shortcut can start:
    // the sharing actions plus the screen-recording, repeat, Copy text and Copy image actions.
    static QStringList invocableActionNames();
    // Routed actions in the command order: actionTable() without repeat and text.
    static QStringList presentationOrder();
    // The optional recording route; absent documents inherit the region route.
    static QString recordingActionName();
    // Repeat last region (#1363): a shortcut only, always on the region route.
    static QString repeatActionName();
    // Copy text (#1428): route-free. It has a hotkey and no destination, archive,
    // naming or publication, so it is in no output list and never output_required.
    static QString textActionName();
    // Copy image from region (#2178): route-free like Copy text. The selected
    // region's PNG goes to the clipboard only: no file, upload or History entry.
    static QString imageCopyActionName();
    // Capture scrolling region & edit (#2183): in settings only its hotkey, on the edit route.
    // The tray, the Capture region & edit ▾ menu and that hotkey start a scrolling capture
    // that opens in the editor (`edit` with source `scroll`).
    static QString scrollEditActionName();
    // Hotkey-only actions added for the redesigned Settings → Hotkeys page: hyphen-free IDs
    // so every desktop backend (including Budgie's labwc bridge) accepts them.
    static QString regionEncryptedActionName();
    static QString uploadFilesActionName();
    static QString uploadEncryptedActionName();
    static QString albumActionName();
    static QString albumImagesActionName();
    static QString shortenActionName();
    static QStringList extraShortcutActionNames();
    // Settings → Hotkeys groups (Option A, 2026-12-03): Screen capture (10), Copy to clipboard (3),
    // Upload (3), Albums (2). Used by Settings → Hotkeys only; tray and action bar keep actionTable().
    struct HotkeyGroup { QString title; QStringList actions; };
    static const QList<HotkeyGroup>& hotkeyGroups();
    // All 18 hotkey action IDs in Settings → Hotkeys order.
    static QStringList shortcutOrder();
    // One row per command the tray, the window's action bar, Settings → Hotkeys
    // and the output lists show: its action ID, full name, the bar's label
    // (empty when the bar has no button for it) and its group. The order is the
    // order every surface uses, in four groups (council 2026-12-02): Capture (region,
    // repeat, window, monitor, desktop, scroll), Edit/Record (edit, scrolledit,
    // record), Copy (text, copyimage, shorten) and Upload/Make (clipboard, upload-files,
    // album, album-images). The last three start no action and have no hotkey
    // (hotkey false): they are tray rows and bar entries only, never in
    // shortcutOrder(), invocableActionNames() or action.invoke. Each surface
    // filters and places from this table; none keeps its own list.
    struct Command { QString action, label, barLabel; int group = 0; bool routed = true; bool hotkey = true; };
    static const QList<Command>& actionTable();
    // The full name of an action ID ("Capture region"), empty for an unknown one.
    static QString actionLabel(const QString& action);
    // The group an action belongs to (0 to 3); -1 for an unknown one.
    static int actionGroup(const QString& action);
    // Delays a capture can start after, in seconds; 0 is immediate.
    static QStringList mainCaptureChoices();
    static QList<int> captureDelayChoices();
    // Captures that take delaySeconds: region, window, monitor, desktop, repeat,
    // edit and text. An edit is delayed only when it captures the screen
    // (delayableEditSource): the clipboard and a file have nothing to wait for.
    static bool delayableAction(const QString& action);
    static bool delayableEditSource(const QString& source);
    // Adds absent edit and record actions inheriting the region route without a shortcut,
    // an absent monitor action copying the desktop route, and absent repeat and text keys.
    static QJsonObject normalized(const QJsonObject&);
    // The document with Quick redact's saved lists in their stored form (#1618): words
    // trimmed, patterns as written, each exact repeat kept once. Every save path writes
    // this form, whoever supplied the document (the Settings window, settings.patch,
    // the CLI or an agent); entries that are not strings are left for validation.
    static QJsonObject withCleanRedactLists(const QJsonObject&);
    // The document without what the user never set (#2803): an action that is only an empty
    // hotkey, an empty shortener list and a null clipboard shortener. normalized() reads each the
    // same when absent. Every save writes this form, so an older version that rejects keys it
    // doesn't know can still load the file.
    static QJsonObject withoutUnsetKeys(const QJsonObject&);
    // textjob::redactPatternError, plus the length counted on the pattern as it runs: a pattern is never trimmed
    // when it is matched (its spaces can matter), so its 500 code points are the whole expression. Settings and
    // redactText both use this. Empty when valid.
    static QString quickRedactPatternError(const QString& pattern);
    // The document with its profiles in the given ID order. The order must name
    // every profile exactly once; nothing else in the document changes.
    static Error reorderProfiles(const QJsonObject& document, const QJsonArray& order, QJsonObject& reordered);
    // The current destination that serves an upload's recorded destination (#1759): the same
    // destination while it exists with the same service, else, for S3, Cloudflare R2 and Backblaze
    // B2 only, one of the same service that points at the same place (S3: endpoint and bucket; R2:
    // account, jurisdiction and bucket; B2: API address and bucket). Empty when the destination was
    // removed from Destinations. `destination` is a receipt's Destination::toJson.
    static QJsonObject profileForDestination(const QJsonObject& destination, const QJsonArray& profiles);
};
}
