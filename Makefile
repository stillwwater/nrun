CC = clang
LD = lld-link

CFLAGS = \
	-c -std=c99 \
	-Wall -Wextra -Wshadow \
	-Wno-unused-parameter -Wno-missing-field-initializers \
	-D_CRT_SECURE_NO_WARNINGS -DNOMINMAX -DWIN32_LEAN_AND_MEAN -DUNICODE

LDFLAGS = /nologo /debug /incremental:no /defaultlib:libcmt /manifest:embed

!if "$(DEBUG)" == "0"
CFLAGS = $(CFLAGS) -DNDEBUG -O2
!else
CFLAGS = $(CFLAGS) -DDEBUG -g
!endif

all: build/ nrun.exe

run: all
	@start nrun.exe

clean:
	-del /q build\*
	-del /q nrun.exe
	-del /q nrun.pdb

nrun.exe: build/nrun.o build/main.o
	@-taskkill /im nrun.exe /f >nul 2>&1
	$(LD) $(LDFLAGS) /subsystem:windows /out:$@ $** \
		user32.lib gdi32.lib shell32.lib shlwapi.lib ole32.lib dwmapi.lib shcore.lib advapi32.lib

build/nrun.o: nrun.c
	$(CC) $(CFLAGS) -o $@ nrun.c

build/main.o: main.c
	$(CC) $(CFLAGS) -o $@ main.c

build/:
	@-mkdir build 2>nul
