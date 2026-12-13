CXX = g++
CXXFLAGS = -std=c++17 -Wall -fPIC
QTFLAGS = $(shell pkg-config --cflags Qt5Widgets)
QTLIBS = $(shell pkg-config --libs Qt5Widgets)

TARGET = bank_gui
SOURCE = src/main.cpp
MOC = moc

all: $(TARGET)

src/main.moc: $(SOURCE)
	$(MOC) $(SOURCE) -o src/main.moc

$(TARGET): $(SOURCE) src/main.moc
	$(CXX) $(CXXFLAGS) $(QTFLAGS) -o $(TARGET) $(SOURCE) $(QTLIBS)

clean:
	rm -f $(TARGET) src/main.moc

