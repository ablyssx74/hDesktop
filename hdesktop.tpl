name			$(GUI_TARGET)
version			$(VERSION)-$(REVISION)
architecture	$(ARCH)
summary 		"hDesktop"
description 	"hDesktop - SDL2 OpenGL Hyrbid Desktop Manager"
packager		"ablyss <hdesktop@epluribusunix.net>"
vendor			"epluribusunix.net Project"
licenses {
	"MIT"
}
copyrights {
	"$(YEAR) ablyss"
}
provides {
	$(GUI_TARGET) = $(VERSION)-$(REVISION)
}
requires {
	haiku
	libsdl2$(is32bit)
	curl$(is32bit)
	librsvg$(is32bit)
}	
pre-uninstall-scripts {
	"boot/pre-uninstall/$(GUI_TARGET)-icons.sh"
}
urls {
	"https://github.com/ablyssx74/hdesktop"
}
