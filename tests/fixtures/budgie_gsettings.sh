#!/bin/bash
# Stands in for gsettings and for Budgie's labwc bridge: get SCHEMA KEY / set SCHEMA KEY VALUE /
# reset-recursively SCHEMA, stored as "SCHEMA KEY<TAB>VALUE" lines. Each change writes rc.xml anew.
store="$FAKE_GSETTINGS_STORE"; touch "$store"; sleep "${FAKE_GSETTINGS_DELAY:-0}"
media=org.buddiesofbudgie.settings-daemon.plugins.media-keys
value() { grep -F -- "$1 $2	" "$store" | tail -n1 | cut -f2-; }
drop() { grep -v -F -- "$1" "$store" > "$store.tmp"; mv "$store.tmp" "$store"; }
case "$1" in
 get) v=$(value "$2" "$3"); if [ -n "$v" ]; then echo "$v"; elif [ "$3" = custom-keybindings ]; then echo "@as []"; else echo "''"; fi; exit ;;
 set) drop "$2 $3	"; printf '%s %s\t%s\n' "$2" "$3" "$4" >> "$store" ;;
 reset-recursively) drop "$2 " ;;
esac
{ echo '<?xml version="1.0"?><labwc_config><keyboard>'
  for path in $(value $media custom-keybindings | sed 's/@as//' | tr -d "[],'"); do
   key=$(value "$media.custom-keybinding:$path" binding | sed "s/'//g; s/<Primary>/C-/; s/<Control>/C-/; s/<Ctrl>/C-/; s/<Alt>/A-/; s/<Shift>/S-/; s/<Super>/W-/")
   command=$(value "$media.custom-keybinding:$path" command | tr -d "'")
   echo "<keybind key=\"${key:-undefined}\" bridge=\"$(basename "$path")\"><action name=\"Execute\" command=\"$command\"/></keybind>"
  done
  echo '</keyboard></labwc_config>'; } > "$FAKE_RC.tmp"
mv "$FAKE_RC.tmp" "$FAKE_RC"
