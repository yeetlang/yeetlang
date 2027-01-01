#!/bin/bash
# check_sync.sh — is your tree carrying all the UI/theme platform changes?
#
# A theme can carry a value that nothing reads — it parses cleanly, renders as
# the old default, and looks like the change never happened. This greps for one
# marker per change in the Graphics.UI / Graphics.Theme module sources.
#
# (Paths updated for the platform-modules layout: the stdlib was retired in
# steps P5/P6 and these files now live under platform/modules/<Path>/extern/.)
#
# Run from the repo root.  Exit 0 = in sync.
W=platform/modules/Yeet.Graphics.UI/extern/yeet_graphics_ui_widgets.h
T=platform/modules/Yeet.Graphics.Theme/extern/yeet_graphics_theme.h
C=platform/modules/Yeet.Graphics.Theme/extern/yeet_graphics_theme.cpp
D=platform/modules/Yeet.Graphics.UI/extern/yeet_graphics_ui_defaults.h
fail=0
chk() { # marker file description
  local n; n=$(grep -c -- "$1" "$2" 2>/dev/null || echo 0)
  if [ "$n" -gt 0 ]; then printf "  ok    %s\n" "$3"
  else printf "  MISS  %s   (grep '%s' %s)\n" "$3" "$1" "$2"; fail=1; fi
}
echo "platform sync check"
chk "_sbW()"                "$W" "scrollbar thickness from trackThickness"
chk "headerGap"             "$W" "tab header gap is a theme key"
chk "drawSurface"           "$W" "single surface painter (fill + border)"
chk "bg == s.backgroundColor" "$W" "drawSurface renders vertical gradients"
chk "struct UIDefaults"     "$D" "unthemed baseline palette"
chk "drawEdges"             "$W" "per-edge border painter"
chk "drawBevelCircle"       "$W" "circular bevel (radio buttons)"
chk "drawTabTop"            "$W" "chamfered open-bottom tabs"
chk "textFor"               "$W" "state-aware text colour"
chk "style.fontWeight"      "$W" "fontWeight reaches drawText"
chk "_base_style"           "$W" "theme-switch leak fix"
chk "borderColorInnerTop"   "$T" "per-edge border colours in ComponentStyle"
chk "_splitTRBL"            "$C" "TRBL shorthand parser"
chk "setHeaderGap"          "$T" "headerGap setter"
echo
if [ "$fail" = 0 ]; then
  echo "  in sync — every UI/theme change is present"
else
  echo "  OUT OF SYNC — a named file is missing the marker."
  echo "  A missing platform file makes theme values silently do nothing."
fi
exit $fail
