# A host window for trying out how qView gets embedded into another program, see docs/embedding.md.
# Windows only.

!win32: error("Embedding is only supported on Windows")

QT += core gui widgets network
CONFIG += c++17
CONFIG -= debug_and_release debug_and_release_target

TARGET = embedhost
TEMPLATE = app
LIBS += -luser32 -lgdi32 -lversion -lole32

SOURCES += main.cpp host.cpp checks.cpp
HEADERS += host.h checks.h
RESOURCES += samples.qrc
