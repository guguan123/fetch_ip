# 编译器设置
CC = gcc
RES = windres
CFLAGS = -Wall -Wextra -O2
LDFLAGS = -municode -mwindows
LIBS = -lwininet -lcomctl32 -ldwmapi

# 目标文件名
TARGET = fetch_ip.exe

# 源文件
SRCS = main.c
RC_SRC = resource.rc
RC_OBJ = resource.o

all: $(TARGET)

$(TARGET): $(SRCS) $(RC_OBJ)
	$(CC) $(CFLAGS) $(SRCS) $(RC_OBJ) -o $(TARGET) $(LDFLAGS) $(LIBS)

$(RC_OBJ): $(RC_SRC) fetch_ip.exe.manifest
	$(RES) $(RC_SRC) -O coff -o $(RC_OBJ)
