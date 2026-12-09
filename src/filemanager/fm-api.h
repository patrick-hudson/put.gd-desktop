// Selects the file manager's extension API for the shared plugin source (#1105).
#pragma once
#if defined(PUTGD_FM_NAUTILUS)
#include "nautilus-api.h"
#elif defined(PUTGD_FM_CAJA)
#include "caja-api.h"
#else
#error "Define PUTGD_FM_NAUTILUS or PUTGD_FM_CAJA"
#endif

#include "encrypted-entry.h"
// The menu text: PUTGD_STR_FILEMANAGER_*, generated from src/strings/en/filemanager.toml.
#include "putgd-strings.h"

#define PUTGD_FM_LAUNCHER "/usr/bin/putgd-launcher"
#define PUTGD_FM_ICON "putgd"
