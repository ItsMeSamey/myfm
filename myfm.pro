TEMPLATE = lib
CONFIG += release link_pkgconfig plugin
TARGET = myfm_gui
contains(CONFIG, myfm_native_qa): DEFINES += MYFM_NATIVE_QA
UI_ROOT = "$$(SMALLTHINGZ_UI)"
isEmpty(UI_ROOT): error(Run build.sh to stage the pinned SmallThingz UI)
OBJECTS_DIR = .obj/$$basename(UI_ROOT)
!include("$$UI_ROOT/native/applications/myfm/myfm.pri"): error(Missing MyFM frontend)
INCLUDEPATH += "$$PWD/ui"
HEADERS += $$files("$$PWD/ui/*.hpp")
PKGCONFIG += gio-2.0 gio-unix-2.0
LIBS += $$PWD/target/release/libmyfm_ui.a -lmysync -ldl -lpthread -lm
PRE_TARGETDEPS += $$PWD/target/release/libmyfm_ui.a $$PWD/ui/myfm-gui.exports
# This is an executable-owned presentation module, not a public Rust/C++ ABI.
# Only the authenticated loader's entry is visible; archive internals stay
# local, allowing the section collector to discard genuinely unused code.
QMAKE_LFLAGS += -Wl,--gc-sections -Wl,--exclude-libs,libmyfm_ui.a
QMAKE_LFLAGS += -Wl,--version-script,$$shell_quote($$PWD/ui/myfm-gui.exports)
QMAKE_CXXFLAGS += -fvisibility=hidden

# Leave the verified upstream source cache immutable.
UI_MAIN = "$$UI_ROOT/native/applications/myfm/main.cpp"
UI_HOOK = "$$PWD/scripts/linked_devices_ui.py"
UI_LOCAL = "$$OUT_PWD/myfm-main.cpp"
!system(python3 $$shell_quote($$UI_HOOK) $$shell_quote($$UI_MAIN) $$shell_quote($$UI_LOCAL)): error(Cannot integrate LinkedDevices)
QMAKE_INTERNAL_INCLUDED_FILES += $$UI_HOOK $$UI_MAIN
SOURCES -= $$UI_MAIN
SOURCES += $$UI_LOCAL "$$PWD/ui/linked_devices.cpp" "$$PWD/ui/desktop_cli.cpp"
