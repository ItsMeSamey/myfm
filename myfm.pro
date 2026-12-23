QT += widgets concurrent network
CONFIG += c++20 release
TARGET = myfm
SOURCES += ui/main.cpp

HEADERS += ui/mtp_session.hpp
HEADERS += ui/usage_session.hpp ui/usage_panel.hpp ui/usage_ipc.hpp

HEADERS += ui/dialog_size.hpp
