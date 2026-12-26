CONFIG += release link_pkgconfig
TARGET = myfm
UI_ROOT = "$$(SMALLTHINGZ_UI)"
isEmpty(UI_ROOT): error(Run build.sh to stage the pinned SmallThingz UI)
OBJECTS_DIR = .obj/$$basename(UI_ROOT)
!include("$$UI_ROOT/native/applications/myfm/myfm.pri"): error(Missing MyFM frontend)
INCLUDEPATH += "$$PWD/ui"
HEADERS += $$files("$$PWD/ui/*.hpp")
PKGCONFIG += gio-2.0 gio-unix-2.0
LIBS += $$PWD/target/release/libmyfm_ui.a -ldl -lpthread -lm
PRE_TARGETDEPS += $$PWD/target/release/libmyfm_ui.a
QMAKE_LFLAGS += -Wl,--gc-sections
