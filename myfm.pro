QT += widgets concurrent network dbus
CONFIG += c++20 release
TARGET = myfm
SOURCES += ui/main.cpp

HEADERS += ui/mtp_session.hpp ui/mtp_stage_cleanup.hpp
HEADERS += ui/usage_session.hpp ui/usage_panel.hpp ui/usage_ipc.hpp

HEADERS += ui/dialog_size.hpp

HEADERS += ui/directory_model_abi.hpp
LIBS += $$PWD/target/release/libmyfm_ui.a -ldl -lpthread -lm
PRE_TARGETDEPS += $$PWD/target/release/libmyfm_ui.a

QMAKE_LFLAGS += -Wl,--gc-sections

HEADERS += ui/sharp_style.hpp

HEADERS += ui/visual_admission.hpp ui/thumbnail_invalidation.hpp
HEADERS += ui/chrome_metrics.hpp ui/system_palette.hpp

HEADERS += ui/thin_scroll.hpp

CONFIG += link_pkgconfig
PKGCONFIG += gio-2.0 gio-unix-2.0
HEADERS += ui/open_with.hpp ui/local_launch.hpp ui/local_launch_fixture.hpp

HEADERS += ui/properties_dialog.hpp

HEADERS += ui/file_drag.hpp

HEADERS += ui/mtp_operations.hpp ui/menu_geometry_fixture.hpp
HEADERS += ui/mtp_drag_capability.hpp ui/mtp_drag_task.hpp ui/mtp_cooperative_drop.hpp ui/mtp_clipboard_capability.hpp ui/mtp_cooperative_clipboard.hpp

HEADERS += ui/inline_rename.hpp ui/operation_tasks.hpp ui/operation_task_panel.hpp ui/compact_switch.hpp

HEADERS += ui/selection_band.hpp ui/secondary_dialogs.hpp
