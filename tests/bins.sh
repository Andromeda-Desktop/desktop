# Sourced by the test scripts, with $ROOT set: the programs they start, all from the one root build folder.
# An environment variable of the same name wins, such as FILES=/usr/bin/andromeda-files.
SUBPROJECTS=$ROOT/build/subprojects
NOCTALIA=${NOCTALIA:-$SUBPROJECTS/shell/andromeda-shell}
FILES=${FILES:-$SUBPROJECTS/files/andromeda-files}
VIEWER=${VIEWER:-$SUBPROJECTS/viewer/andromeda-viewer}
PLAYER=${PLAYER:-$SUBPROJECTS/player/andromeda-player}
EDITOR_APP=${EDITOR_APP:-$SUBPROJECTS/editor/andromeda-editor}
TERMINAL_APP=${TERMINAL_APP:-$SUBPROJECTS/terminal/andromeda-terminal}
PTYD=${PTYD:-$SUBPROJECTS/terminal/andromeda-ptyd}
STORE=${STORE:-$SUBPROJECTS/store/andromeda-app-store}
TIME=${TIME:-$SUBPROJECTS/time/andromeda-time}
MARKUP=${MARKUP:-$SUBPROJECTS/markup/andromeda-markup}
# The helper of this build, never the installed one: a test runs the helper its apps speak to.
PREVIEW_HELPER=${PREVIEW_HELPER:-$SUBPROJECTS/andromeda-preview/andromeda-preview-helper}
THUMBNAILER=${THUMBNAILER:-$SUBPROJECTS/andromeda-preview/andromeda-thumbnailer}
