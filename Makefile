# 编译器设置
CC = gcc
RES = windres
CFLAGS = -Wall -municode -mwindows -O2
LIBS = -lwinhttp -lcomctl32 -luser32 -ldwmapi

# 目标文件名
TARGET = fetch_ip.exe

# 所有的源文件
SRCS = main.c
RC_SRC = resource.rc
RC_OBJ = resource.o

all: $(TARGET)

$(TARGET): $(SRCS) $(RC_OBJ)
	$(CC) $(CFLAGS) $(SRCS) $(RC_OBJ) -o $(TARGET) $(LIBS)

$(RC_OBJ): $(RC_SRC) app.manifest
	$(RES) $(RC_SRC) $(RC_OBJ)

clean:
	rm -f $(TARGET) $(RC_OBJ)
