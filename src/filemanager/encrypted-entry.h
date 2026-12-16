// "Upload encrypted with put.gd" hides where encrypting can't work (#2136): the
// resident keeps this marker under the user's data folder while the destination Upload with put.gd goes to can't serve an
// encrypted page, or there is none. Its presence hides the entry; no marker shows
// it. The plugins check it with one access() per menu, the Nemo and FileManager-Actions
// entries with the shell test in their packaged files. Plain C, no includes: the
// resident, the GTK plugins and the Qt plugins all use it. The data folder is
// $XDG_DATA_HOME only when it is absolute; unset, empty or relative means
// $HOME/.local/share, as the XDG spec says, for the writer and every reader.
#pragma once
#define PUTGD_FM_ENCRYPTED_HIDDEN "putgd/file-manager/encrypted-entry-hidden"

// "Upload with put.gd" offers only the files an image host takes ("Other uploads go to"):
// while the destination it goes to takes only some types and sends the rest nowhere, the
// resident keeps this marker beside the other, holding the extensions it takes, one per line
// in lowercase; a trailing '*' matches every extension it starts. The Nautilus, Caja and
// Peony plugins read it at each menu and leave the entry out unless every selected item's
// name ends in one of them. Static entries (KIO service menus, Nemo and FileManager-Actions)
// can't, and the resident refuses the selection with the fix instead.
#define PUTGD_FM_IMAGES_ONLY "putgd/file-manager/upload-images-only"
// Whether `name` (a file name, a path or a URI) ends in an extension `list` (the marker's
// contents) holds. No extension, or a name ending in '/', takes nothing.
static inline int putgd_fm_takes(const char *list, const char *name) {
  const char *base = name, *dot = 0, *at;
  for(at = name; *at; ++at) if(*at == '/') base = at + 1;
  for(at = base; *at; ++at) if(*at == '.') dot = at;
  if(!dot || dot == base || !dot[1]) return 0;
  const char *line = list;
  while(*line) {
    const char *end = line;
    while(*end && *end != '\n' && *end != '\r') ++end;
    const char *ext = dot + 1, *pattern = line;
    int ok = end > line;
    while(ok && pattern < end) {
      if(*pattern == '*' && pattern + 1 == end) break;
      char c = *ext;
      if(c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
      if(!c || c != *pattern) ok = 0;
      else { ++ext; ++pattern; }
    }
    if(ok && (pattern < end || !*ext)) return 1;
    line = *end ? end + 1 : end;
  }
  return 0;
}
