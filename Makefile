# Compiler definitions
CXX = g++
CXXFLAGS = -Wall -O3 -I./compat -I/boot/system/develop/headers/private/app -I/boot/system/develop/headers/private/tracker -I./tracker -I/boot/system/develop/headers/private/interface


# Target binary definitions
GUI_TARGET = hdesktop
# The one place a release changes is the VERSION file (v1.0.63): the program, the package and the resource all take it from there.
VERSION := $(shell tr -d 'v \r\n' < VERSION)
V_MAJOR := $(word 1,$(subst ., ,$(VERSION)))
V_MINOR := $(word 2,$(subst ., ,$(VERSION)))
V_MIDDLE := $(word 3,$(subst ., ,$(VERSION)))
PACKAGE_DIR := build/package
REVISION = 1

# Shared target architectures
UNAME_M := $(shell uname -m)
ifeq ($(UNAME_M), BePC)
    CXX = g++-x86 
    ARCH = x86_gcc2
    INCLUDE = -L/boot/system/lib/x86 
    is32bit = _x86
    DEFINES += -DIS_HAIKU_32BIT
    PC_TARGET = hDesktopProcessController
    WS_TARGET = hDesktopWorkspaces
else
    CXX = g++
    ARCH = x86_64
    INCLUDE = -L/boot/system/lib
    # SnakeTracker's own libtracker (it draws the Tracker icon's menu in its look) is taken when that folder exists; a missing
    # folder is skipped, and the system's libtracker is used. (Not for 32-bit: SnakeTracker's is gcc 2 there, hDesktop is not.)
    SNAKE_RPATH = -Wl,-rpath,/boot/system/apps/SnakeTracker/lib
endif

DEFINES := $(DEFINES)
DEFINES += -DAPP_LOCAL_VERSION=\"v$(VERSION)\"

# =========================================================================
# FIXED SOURCE MAPPING PARAMETERS (Merged the new tray component target)
# =========================================================================
GUI_SRCS = hdesktop.cpp 
GUI_OBJS = $(GUI_SRCS:.cpp=.o)
GUI_RSRCS = hdesktop.rsrc

# The item hdesktop puts in the Deskbar's tray to get the other items' live pictures. It runs inside the Deskbar, so on
# 32-bit it is built with the compiler the Deskbar is built with (gcc 2), unlike hdesktop itself.
HELPER_TARGET = hDesktopTrayHelper
ifeq ($(UNAME_M), BePC)
    HELPER_CXX = g++
else
    HELPER_CXX = $(CXX)
endif


# The window that fetches the QNX themes' window decorators: a program of its own.
DECOR_TARGET = hDesktopDecorHelper

# The window that offers an update of hDesktop, downloads and installs it.
UPDATE_TARGET = hDesktopUpdateHelper
# Run when the package is removed: puts the user's own icons back if an icon theme is applied.
RESTORE_TARGET = hDesktopIconRestore

# Shared linking assets
# -lgame: BDirectWindow's own symbols live in Haiku's separate Game Kit lib,
# not libbe itself -- needed for SetupDirectCaptureIfNeeded()'s DirectCaptureWindow.
LIBS = -L./lib -lbe -lgame -ltracker -ltranslation -lmedia -lSDL2 -lGL -lGLU -llocalestub -lcurl


# OPTIMIZED: Added garbage collection linking flags and symbol stripping (-s)
LDFLAGS = $(INCLUDE) -Wl,--gc-sections -s $(SNAKE_RPATH)

# Master target execution rule
all: $(GUI_TARGET) $(HELPER_TARGET) $(DECOR_TARGET) $(UPDATE_TARGET) $(RESTORE_TARGET) $(PC_TARGET) $(WS_TARGET)

$(HELPER_TARGET): tray_helper.cpp shell/tray_helper.h tray_helper.rdef
	$(HELPER_CXX) -O2 -Wall -I/boot/system/develop/headers/private/interface -o $(HELPER_TARGET) tray_helper.cpp -lbe
	rc -o tray_helper.rsrc tray_helper.rdef
	xres -o $(HELPER_TARGET) tray_helper.rsrc
	mimeset -f $(HELPER_TARGET)

$(DECOR_TARGET): shell/decor_helper.cpp shell/qnx_decor.h decor_helper.rdef
	$(CXX) -O2 -Wall $(INCLUDE) -I/boot/system/develop/headers/private/interface -I/boot/system/develop/headers/private/shared -o $(DECOR_TARGET) shell/decor_helper.cpp -lbe -lshared -lcurl
	rc -o decor_helper.rsrc decor_helper.rdef
	xres -o $(DECOR_TARGET) decor_helper.rsrc
	mimeset -f $(DECOR_TARGET)

$(UPDATE_TARGET): update_helper.cpp update_helper.h update_helper.rdef
	$(CXX) -O2 -Wall $(INCLUDE) -I/boot/system/develop/headers/private/interface -I/boot/system/develop/headers/private/shared -o $(UPDATE_TARGET) update_helper.cpp -lbe -lshared -lcurl
	rc -o update_helper.rsrc update_helper.rdef
	xres -o $(UPDATE_TARGET) update_helper.rsrc
	mimeset -f $(UPDATE_TARGET)

$(RESTORE_TARGET): icon_restore.cpp icon_theme.h
	$(CXX) -O2 -Wall -Wno-multichar $(INCLUDE) -I/boot/system/develop/headers/private/interface -I/boot/system/develop/headers/private/shared -o $(RESTORE_TARGET) icon_restore.cpp -lbe -ltranslation -lshared
	mimeset -f $(RESTORE_TARGET)

# ProcessController, built from Haiku's own source (compat/processcontroller, MIT) with the compiler hDesktop is built with.
# 32-bit only: the system's ProcessController is a gcc 2 program there, and a gcc 13 program such as hDesktop cannot load it
# ("Could not resolve symbol '__ti7BWindow'"); on 64-bit there is one ABI and the system's is loaded. It is loaded as an add-on
# (instantiate_deskbar_item), as the system's is, from hDesktop's data folder.
PC_DIR = compat/processcontroller
PC_SRCS = $(wildcard $(PC_DIR)/*.cpp)
ifdef PC_TARGET
$(PC_TARGET): $(PC_SRCS) $(wildcard $(PC_DIR)/*.h) $(PC_DIR)/ProcessController.rdef
	$(CXX) -O2 -fPIC -Wno-multichar -I/boot/system/develop/headers/private/app -I/boot/system/develop/headers/private/interface -I/boot/system/develop/headers/private/shared -I/boot/system/develop/headers/private/system -I/boot/system/develop/headers/private/system/arch/x86 -I/boot/system/develop/headers/private $(INCLUDE) -o $(PC_TARGET) $(PC_SRCS) -lbe -lshared -llocalestub
	rc -o $(PC_TARGET).rsrc $(PC_DIR)/ProcessController.rdef
	xres -o $(PC_TARGET) $(PC_TARGET).rsrc
	mimeset -f $(PC_TARGET)
endif

# Workspaces, the same way (compat/workspaces: one source file; "Missing library libstdc++.r4.so" when the system's is loaded).
WS_DIR = compat/workspaces
ifdef WS_TARGET
$(WS_TARGET): $(WS_DIR)/Workspaces.cpp $(WS_DIR)/Workspaces.rdef
	$(CXX) -O2 -fPIC -Wno-multichar -I/boot/system/develop/headers/private/app -I/boot/system/develop/headers/private/interface -I/boot/system/develop/headers/private/shared -I/boot/system/develop/headers/private/system -I/boot/system/develop/headers/private $(INCLUDE) -o $(WS_TARGET) $(WS_DIR)/Workspaces.cpp -lbe -lshared -llocalestub
	rc -o $(WS_TARGET).rsrc $(WS_DIR)/Workspaces.rdef
	xres -o $(WS_TARGET) $(WS_TARGET).rsrc
	mimeset -f $(WS_TARGET)
endif

hdesktop.o: shell/tray_helper.h shell/qnx_theme.h shell/shell_widgets.h shell/xp_theme.h shell/eleven_theme.h shell/ocean_theme.h shell/qnx_decor.h shell/wallpaper_color.h update_helper.h settings_backup.h icon_theme.h

# Link the graphical desktop client binary
$(GUI_TARGET): $(GUI_OBJS) $(GUI_RSRCS)
	$(CXX) $(CXXFLAGS) $(LDFLAGS) -o $(GUI_TARGET) $(GUI_OBJS) $(LIBS) 
	xres -o $(GUI_TARGET) $(GUI_RSRCS)
	mimeset -f $(GUI_TARGET)



# Compile visual layout script components
# (the version fields of the resource are filled in from the VERSION file)
%.rsrc: %.rdef VERSION
	sed -e 's/@V_MAJOR@/$(V_MAJOR)/' -e 's/@V_MINOR@/$(V_MINOR)/' -e 's/@V_MIDDLE@/$(V_MIDDLE)/' -e 's/@VERSION@/$(VERSION)/' $< > $*.version.rdef
	rc -o $@ $*.version.rdef
	rm -f $*.version.rdef

# General object file compilation hooks (the version is compiled in: a new VERSION means a new build)
$(GUI_OBJS): VERSION
%.o: %.cpp
	$(CXX) $(DEFINES) $(CXXFLAGS) -c $< -o $@

# Deep system cleaning target
clean:
	rm -f *.o *.rsrc *.version.rdef $(GUI_TARGET) $(HELPER_TARGET) $(DECOR_TARGET) $(UPDATE_TARGET) $(RESTORE_TARGET) hDesktopProcessController hDesktopWorkspaces
	rm -f $(NAME) *.hpkg
	rm -rf build

.PHONY: all clean




release: all
	@[ -n "$(PACKAGE_DIR)" ] || { echo "PACKAGE_DIR is undefined"; exit 1; }
	rm -rf "./$(PACKAGE_DIR)"
	mkdir -p $(PACKAGE_DIR)
	sed -e 's/$$(GUI_TARGET)/$(GUI_TARGET)/g' -e 's/$$(REVISION)/$(REVISION)/g' -e 's/$$(is32bit)/$(is32bit)/g' -e 's/$$(VERSION)/$(VERSION)/g' -e 's/$$(ARCH)/$(ARCH)/' -e 's/$$(YEAR)/$(shell date +%Y)/' $(GUI_TARGET).tpl > $(PACKAGE_DIR)/.PackageInfo
	mkdir -p $(PACKAGE_DIR)/apps
	mkdir -p $(PACKAGE_DIR)/bin
	mkdir -p $(PACKAGE_DIR)/data/deskbar/menu/Applications
	cp $(GUI_TARGET) $(PACKAGE_DIR)/apps/$(GUI_TARGET)
	mkdir -p $(PACKAGE_DIR)/data/$(GUI_TARGET)
	cp -a $(HELPER_TARGET) $(PACKAGE_DIR)/data/$(GUI_TARGET)/$(HELPER_TARGET)
	cp -a $(DECOR_TARGET) $(PACKAGE_DIR)/data/$(GUI_TARGET)/$(DECOR_TARGET)
	cp -a $(UPDATE_TARGET) $(PACKAGE_DIR)/data/$(GUI_TARGET)/$(UPDATE_TARGET)
	cp -a $(RESTORE_TARGET) $(PACKAGE_DIR)/data/$(GUI_TARGET)/$(RESTORE_TARGET)
	[ -z "$(PC_TARGET)" ] || cp -a $(PC_TARGET) $(PACKAGE_DIR)/data/$(GUI_TARGET)/$(PC_TARGET)
	[ -z "$(WS_TARGET)" ] || cp -a $(WS_TARGET) $(PACKAGE_DIR)/data/$(GUI_TARGET)/$(WS_TARGET)
	mkdir -p $(PACKAGE_DIR)/boot/pre-uninstall
	cp icon_restore.sh $(PACKAGE_DIR)/boot/pre-uninstall/$(GUI_TARGET)-icons.sh
	chmod 755 $(PACKAGE_DIR)/boot/pre-uninstall/$(GUI_TARGET)-icons.sh
	ln -s /boot/system/apps/$(GUI_TARGET) $(PACKAGE_DIR)/bin/$(GUI_TARGET)
	ln -s /boot/system/apps/$(GUI_TARGET) $(PACKAGE_DIR)/data/deskbar/menu/Applications/$(GUI_TARGET)
	package create -C $(PACKAGE_DIR) $(GUI_TARGET)-$(VERSION)-$(REVISION)-$(ARCH).hpkg	



