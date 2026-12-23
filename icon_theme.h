// Icon themes, shared by hDesktop (icon_theme.h) and SnakeTracker (SnakeIconTheme.h): the two files are the same, change
// both. Either program can apply a theme on its own; both read the same settings, and each is told when the other did.
//
// A theme is a folder in one of the "IconThemes" folders:
//   theme.info                   "key=value" lines: name, author, license, link, comment
//   <supertype>/<subtype>        the icon of a kind of file (PNG or SVG)
//   tracker/<role>               the icon of folders in general, a system folder, a disk, the Trash and the like
//
// Besides "My icons" and the themes there is "Haiku icons": the icons the system came with.
//
// Applying a theme writes what SnakeTracker's "Edit icon" would (settings/Tracker/SnakeIcons), registers the kinds'
// icons in the system's list of file types (16 and 32 pixels there, as the list holds no larger pictures) and sets
// hDesktop's Trash. What was there before is kept first, in settings/IconThemes_mine, and "My icons" puts it back.
//
// (C++98: the 32-bit SnakeTracker is built with gcc 2.)
#ifndef ICON_THEME_H
#define ICON_THEME_H


#include <Bitmap.h>
#include <DataIO.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <IconUtils.h>
#include <Message.h>
#include <Messenger.h>
#include <Mime.h>
#include <NodeInfo.h>
#include <Path.h>
#include <String.h>
#include <TranslationUtils.h>
#include <Volume.h>
#include <VolumeRoster.h>
#include <fs_attr.h>

#include <algorithm>
#include <dlfcn.h>
#include <math.h>
#include <syslog.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <vector>


namespace IconThemes {

// sent to Tracker, the Deskbar and hDesktop after a change: draw the icons again
static const uint32 kChanged = 'SnIt';

// the name that stands for the system's own icons (no theme folder starts with "@")
static const char* const kStock = "@haiku";


struct Theme {
	BString		name;		// the folder's name; empty stands for "My icons"
	BString		path;
	BString		author;
	BString		license;
	BString		link;
	BString		comment;
};


// #pragma mark - files


static inline bool
SettingsFile(const char* name, BPath* path)
{
	return find_directory(B_USER_SETTINGS_DIRECTORY, path, true) == B_OK && path->Append(name) == B_OK;
}


static inline bool
ReadAll(const char* path, std::vector<char>& data)
{
	BFile file(path, B_READ_ONLY);
	off_t length = 0;
	if (file.InitCheck() != B_OK || !file.IsFile() || file.GetSize(&length) != B_OK || length < 0
		|| length > 8 * 1024 * 1024)
		return false;
	data.resize((size_t)length);
	return length == 0 || file.Read(&data[0], data.size()) == (ssize_t)data.size();
}


static inline status_t
WriteAll(const char* path, const void* data, size_t size)
{
	BFile file(path, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() != B_OK)
		return file.InitCheck();
	return size == 0 || file.Write(data, size) == (ssize_t)size ? B_OK : B_IO_ERROR;
}


static inline status_t
CopyFile(const char* from, const char* to)
{
	std::vector<char> data;
	if (!ReadAll(from, data))
		return B_IO_ERROR;
	return WriteAll(to, data.empty() ? NULL : &data[0], data.size());
}


// the names of what a folder holds
static inline std::vector<BString>
Names(const char* folder)
{
	std::vector<BString> names;
	BDirectory directory(folder);
	BEntry entry;
	char name[B_FILE_NAME_LENGTH];
	while (directory.InitCheck() == B_OK && directory.GetNextEntry(&entry) == B_OK) {
		if (entry.GetName(name) == B_OK)
			names.push_back(BString(name));
	}
	return names;
}


static inline BString
Join(const char* folder, const char* name)
{
	BString path(folder);
	path << "/" << name;
	return path;
}


// copies the files of a folder (not of folders within it)
static inline status_t
CopyFolder(const char* from, const char* to)
{
	status_t result = create_directory(to, 0755);
	const std::vector<BString> names = Names(from);
	for (size_t i = 0; i < names.size() && result == B_OK; i++) {
		const BString source = Join(from, names[i].String());
		if (BEntry(source.String()).IsFile())
			result = CopyFile(source.String(), Join(to, names[i].String()).String());
	}
	return result;
}


static inline void
EmptyFolder(const char* folder)
{
	const std::vector<BString> names = Names(folder);
	for (size_t i = 0; i < names.size(); i++) {
		const BString path = Join(folder, names[i].String());
		if (BEntry(path.String()).IsFile())
			unlink(path.String());
	}
}


// #pragma mark - the themes there are


static inline BString
InfoValue(const std::vector<char>& info, const char* key)
{
	if (info.empty())
		return BString();
	BString text(&info[0], (int32)info.size());
	text.Prepend("\n");
	BString start("\n");
	start << key << "=";
	const int32 at = text.FindFirst(start.String());
	if (at < 0)
		return BString();
	const int32 from = at + start.Length();
	int32 end = text.FindFirst('\n', from);
	if (end < 0)
		end = text.Length();
	BString value;
	text.CopyInto(value, from, end - from);
	return value;
}


// the user's own themes come before the installed ones; of two with one name, the first counts
static inline std::vector<Theme>
List()
{
	std::vector<BString> folders;
	const char* extra = getenv("ICON_THEMES_DIR");		// (for tests)
	if (extra != NULL)
		folders.push_back(BString(extra));
	const directory_which places[] = { B_USER_SETTINGS_DIRECTORY, B_USER_NONPACKAGED_DATA_DIRECTORY,
		B_SYSTEM_NONPACKAGED_DATA_DIRECTORY, B_SYSTEM_DATA_DIRECTORY };
	for (size_t i = 0; i < sizeof(places) / sizeof(places[0]); i++) {
		BPath path;
		if (find_directory(places[i], &path) == B_OK && path.Append("IconThemes") == B_OK)
			folders.push_back(BString(path.Path()));
	}

	std::vector<Theme> themes;
	for (size_t i = 0; i < folders.size(); i++) {
		const std::vector<BString> names = Names(folders[i].String());
		for (size_t n = 0; n < names.size(); n++) {
			Theme theme;
			theme.name = names[n];
			theme.path = Join(folders[i].String(), names[n].String());
			std::vector<char> info;
			if (!ReadAll(Join(theme.path.String(), "theme.info").String(), info))
				continue;
			bool known = false;
			for (size_t k = 0; k < themes.size(); k++)
				known |= themes[k].name == theme.name;
			if (known)
				continue;
			theme.author = InfoValue(info, "author");
			theme.license = InfoValue(info, "license");
			theme.link = InfoValue(info, "link");
			theme.comment = InfoValue(info, "comment");
			size_t at = 0;
			while (at < themes.size() && themes[at].name.ICompare(theme.name) < 0)
				at++;
			themes.insert(themes.begin() + at, theme);
		}
	}
	return themes;
}


// the theme applied; empty: the user's own icons
static inline BString
Current()
{
	BPath path;
	std::vector<char> data;
	if (!SettingsFile("IconThemes_active", &path) || !ReadAll(path.Path(), data) || data.empty())
		return BString();
	BString name(&data[0], (int32)data.size());
	name.RemoveAll("\n");
	return name;
}


static inline status_t
SetCurrent(const char* name)
{
	BPath path;
	if (!SettingsFile("IconThemes_active", &path))
		return B_ERROR;
	return WriteAll(path.Path(), name, strlen(name));
}


// #pragma mark - pictures


static inline bool
DrawSvg(const void* data, size_t length, BBitmap* bitmap)
{
	static void* rsvg = dlopen("librsvg-2.so.2", RTLD_NOW | RTLD_GLOBAL);
	static void* cairo = dlopen("libcairo.so.2", RTLD_NOW | RTLD_GLOBAL);
	static void* gobject = dlopen("libgobject-2.0.so.0", RTLD_NOW | RTLD_GLOBAL);
	if (rsvg == NULL || cairo == NULL || gobject == NULL)
		return false;
	void* (*newFromData)(const unsigned char*, size_t, void**)
		= (void* (*)(const unsigned char*, size_t, void**))dlsym(rsvg, "rsvg_handle_new_from_data");
	int (*render)(void*, void*, const double*, void**)
		= (int (*)(void*, void*, const double*, void**))dlsym(rsvg, "rsvg_handle_render_document");
	void (*unref)(void*) = (void (*)(void*))dlsym(gobject, "g_object_unref");
	void* (*surfaceCreate)(int, int, int) = (void* (*)(int, int, int))dlsym(cairo, "cairo_image_surface_create");
	void* (*create)(void*) = (void* (*)(void*))dlsym(cairo, "cairo_create");
	void (*destroy)(void*) = (void (*)(void*))dlsym(cairo, "cairo_destroy");
	void (*surfaceDestroy)(void*) = (void (*)(void*))dlsym(cairo, "cairo_surface_destroy");
	void (*surfaceFlush)(void*) = (void (*)(void*))dlsym(cairo, "cairo_surface_flush");
	unsigned char* (*surfaceData)(void*) = (unsigned char* (*)(void*))dlsym(cairo, "cairo_image_surface_get_data");
	int (*surfaceStride)(void*) = (int (*)(void*))dlsym(cairo, "cairo_image_surface_get_stride");
	if (newFromData == NULL || render == NULL || unref == NULL || surfaceCreate == NULL || create == NULL
		|| destroy == NULL || surfaceDestroy == NULL || surfaceFlush == NULL || surfaceData == NULL
		|| surfaceStride == NULL)
		return false;

	void* handle = newFromData((const unsigned char*)data, length, NULL);
	if (handle == NULL)
		return false;
	const int size = bitmap->Bounds().IntegerWidth() + 1;
	void* surface = surfaceCreate(0 /* ARGB32 */, size, size);
	void* context = surface != NULL ? create(surface) : NULL;
	bool drawn = false;
	if (context != NULL) {
		const double viewport[4] = { 0, 0, (double)size, (double)size };
		drawn = render(handle, context, viewport, NULL) != 0;
		destroy(context);
	}
	if (drawn) {
		surfaceFlush(surface);
		const unsigned char* from = surfaceData(surface);
		const int stride = surfaceStride(surface);
		drawn = from != NULL && stride >= size * 4;
		for (int y = 0; drawn && y < size; y++) {
			const uint8* in = from + y * stride;
			uint8* out = (uint8*)bitmap->Bits() + y * bitmap->BytesPerRow();
			for (int x = 0; x < size; x++, in += 4, out += 4) {
				const unsigned alpha = in[3];
				for (int c = 0; c < 3; c++) {
					const unsigned value = alpha == 0 ? 0 : (in[c] * 255u + alpha / 2) / alpha;
					out[c] = (uint8)(value > 255 ? 255 : value);
				}
				out[3] = (uint8)alpha;
			}
		}
	}
	if (surface != NULL)
		surfaceDestroy(surface);
	unref(handle);
	return drawn;
}


// Whether the picture is a vector icon of Haiku's own (HVIF).
static inline bool
IsVectorIcon(const void* data, size_t length)
{
	return length >= 4 && memcmp(data, "ncif", 4) == 0;
}


// An HVIF, PNG or SVG picture drawn into a square B_RGBA32 bitmap (the others: each pixel the average of the part it covers).
static inline bool
DrawPicture(const void* data, size_t length, BBitmap* bitmap)
{
	if (length == 0)
		return false;
	if (IsVectorIcon(data, length))
		return BIconUtils::GetVectorIcon((const uint8*)data, length, bitmap) == B_OK;
	if (*(const char*)data == '<')
		return DrawSvg(data, length, bitmap);
	BMemoryIO stream(data, length);
	BBitmap* image = BTranslationUtils::GetBitmap(&stream);
	if (image == NULL)
		return false;
	if (image->ColorSpace() != B_RGBA32 && image->ColorSpace() != B_RGB32) {
		BBitmap* full = new BBitmap(image->Bounds(), B_RGBA32);
		if (full->InitCheck() != B_OK || full->ImportBits(image) != B_OK) {
			delete full;
			delete image;
			return false;
		}
		delete image;
		image = full;
	}
	const int size = bitmap->Bounds().IntegerWidth() + 1;
	const int width = image->Bounds().IntegerWidth() + 1, height = image->Bounds().IntegerHeight() + 1;
	const float step = (width > height ? width : height) / (float)size;
	const float left = (size - width / step) / 2.0f, top = (size - height / step) / 2.0f;
	const bool opaque = image->ColorSpace() == B_RGB32;
	int samples = (int)ceilf(step);
	samples = samples < 1 ? 1 : (samples > 8 ? 8 : samples);
	for (int y = 0; y < size; y++) {
		uint8* out = (uint8*)bitmap->Bits() + y * bitmap->BytesPerRow();
		for (int x = 0; x < size; x++, out += 4) {
			float sum[4] = { 0, 0, 0, 0 };
			for (int j = 0; j < samples; j++) {
				for (int i = 0; i < samples; i++) {
					const float sx = (x + (i + 0.5f) / samples - left) * step;
					const float sy = (y + (j + 0.5f) / samples - top) * step;
					if (sx < 0 || sy < 0 || sx >= width || sy >= height)
						continue;
					const uint8* in = (const uint8*)image->Bits() + (int)sy * image->BytesPerRow() + (int)sx * 4;
					const float alpha = opaque ? 255.0f : in[3];
					for (int c = 0; c < 3; c++)
						sum[c] += in[c] * alpha;
					sum[3] += alpha;
				}
			}
			for (int c = 0; c < 3; c++)
				out[c] = sum[3] > 0 ? (uint8)(sum[c] / sum[3]) : 0;
			out[3] = (uint8)(sum[3] / (samples * samples));
		}
	}
	delete image;
	return true;
}


// #pragma mark - the system's list of file types


// (as SnakeBackup keeps it, so that SnakeTracker's "Restore original" reads the same)
static inline void
ReadKindState(const char* kind, BMessage* state)
{
	BMimeType mime(kind);
	if (!mime.IsInstalled())
		return;
	uint8* vector = NULL;
	size_t length = 0;
	if (mime.GetIcon(&vector, &length) == B_OK && vector != NULL && length > 0)
		state->AddData("vector", B_RAW_TYPE, vector, length, false);
	delete[] vector;
	const icon_size sizes[2] = { B_MINI_ICON, B_LARGE_ICON };
	const char* const fields[2] = { "mini", "large" };
	for (int i = 0; i < 2; i++) {
		BBitmap bitmap(BRect(0, 0, sizes[i] - 1, sizes[i] - 1), B_CMAP8);
		if (mime.GetIcon(&bitmap, sizes[i]) == B_OK)
			state->AddData(fields[i], B_RAW_TYPE, bitmap.Bits(), bitmap.BitsLength(), false);
	}
}


static inline status_t
ApplyKindState(const char* kind, const BMessage& state)
{
	BMimeType mime(kind);
	status_t result = mime.InitCheck();
	if (result == B_OK && !mime.IsInstalled())
		result = mime.Install();
	if (result != B_OK)
		return result;
	const icon_size sizes[2] = { B_MINI_ICON, B_LARGE_ICON };
	const char* const fields[2] = { "mini", "large" };
	for (int i = 0; i < 2; i++) {
		const void* data = NULL;
		ssize_t length = 0;
		BBitmap bitmap(BRect(0, 0, sizes[i] - 1, sizes[i] - 1), B_CMAP8);
		if (state.FindData(fields[i], B_RAW_TYPE, &data, &length) == B_OK && length == (ssize_t)bitmap.BitsLength()) {
			memcpy(bitmap.Bits(), data, length);
			mime.SetIcon(&bitmap, sizes[i]);
		} else
			mime.SetIcon((const BBitmap*)NULL, sizes[i]);
	}
	const void* vector = NULL;
	ssize_t length = 0;
	if (state.FindData("vector", B_RAW_TYPE, &vector, &length) == B_OK)
		mime.SetIcon((const uint8*)vector, (size_t)length);
	else
		mime.SetIcon((const uint8*)NULL, 0);
	return B_OK;
}


static inline status_t
RegisterIcon(const char* kind, const void* data, size_t size)
{
	const icon_size sizes[2] = { B_MINI_ICON, B_LARGE_ICON };
	BBitmap* small[2] = { NULL, NULL };
	status_t result = B_OK;
	// both are drawn before the list is touched: a picture that can't be read changes nothing
	for (int i = 0; i < 2 && result == B_OK; i++) {
		BRect bounds(0, 0, sizes[i] - 1, sizes[i] - 1);
		BBitmap full(bounds, B_RGBA32);
		small[i] = new BBitmap(bounds, B_CMAP8);
		if (full.InitCheck() != B_OK || small[i]->InitCheck() != B_OK || !DrawPicture(data, size, &full))
			result = B_ERROR;
		else
			result = BIconUtils::ConvertToCMAP8(&full, small[i]);
	}
	if (result == B_OK) {
		BMimeType mime(kind);
		result = mime.InitCheck();
		if (result == B_OK && !mime.IsInstalled())
			result = mime.Install();
		for (int i = 0; i < 2 && result == B_OK; i++)
			result = mime.SetIcon(small[i], sizes[i]);
		// an HVIF picture is the kind's vector icon, sharp in every program; with another picture, an earlier vector icon
		// goes, as it would be shown in place of the two small ones
		if (result == B_OK) {
			if (IsVectorIcon(data, size))
				result = mime.SetIcon((const uint8*)data, size);
			else
				mime.SetIcon((const uint8*)NULL, 0);
		}
	}
	delete small[0];
	delete small[1];
	return result;
}


// #pragma mark - the user's own icons, kept and put back


static const char* const kHdesktopFiles[] = { "hdesktop_trash_empty_icon", "hdesktop_trash_full_icon" };
// the icon chosen for Tracker: SnakeTracker's (the Deskbar shows it, and hDesktop's dock) and one hDesktop's dock has of its own
static const char* const kTrackerFiles[] = { "snaketracker_tracker_icon.hvif", "hdesktop_tracker_icon" };
// in the saved "My icons": they were saved too (a copy saved before themes touched them has no note, and leaves them alone)
static const char* const kTrackerKept = "tracker-icons-kept";


static inline bool
IconsFolder(BString* path)
{
	BPath settings;
	if (!SettingsFile("Tracker/SnakeIcons", &settings) || create_directory(settings.Path(), 0755) != B_OK)
		return false;
	*path = settings.Path();
	return true;
}


static inline bool
MineFolder(BString* path)
{
	BPath settings;
	if (!SettingsFile("IconThemes_mine", &settings) || create_directory(settings.Path(), 0755) != B_OK)
		return false;
	*path = settings.Path();
	return true;
}


static inline BString
TypeName(const char* kind)
{
	BString name(kind);
	name.ToLower();
	name.ReplaceAll('/', '~');
	name.Prepend("type-");
	return name;
}


// the user's icons for Tracker, noted with "My icons" (\a again: even if they are noted already)
static inline status_t
KeepTrackerIcons(bool again)
{
	BString mine;
	if (!MineFolder(&mine))
		return B_ERROR;
	const BString note = Join(mine.String(), kTrackerKept);
	if (!again && BEntry(note.String()).Exists())
		return B_OK;
	unlink(note.String());
	status_t result = B_OK;
	for (size_t i = 0; i < 2 && result == B_OK; i++) {
		BPath live;
		const BString kept = Join(mine.String(), kTrackerFiles[i]);
		unlink(kept.String());
		if (SettingsFile(kTrackerFiles[i], &live) && BEntry(live.Path()).Exists())
			result = CopyFile(live.Path(), kept.String());
	}
	if (result == B_OK)
		result = WriteAll(note.String(), "", 0);
	return result;
}


static inline status_t
SaveMine()
{
	BString icons, mine;
	if (!IconsFolder(&icons) || !MineFolder(&mine))
		return B_ERROR;
	const BString copy = Join(mine.String(), "SnakeIcons");
	const BString kinds = Join(mine.String(), "kinds");
	unlink(Join(mine.String(), "complete").String());
	create_directory(copy.String(), 0755);
	create_directory(kinds.String(), 0755);
	EmptyFolder(copy.String());
	EmptyFolder(kinds.String());
	status_t result = CopyFolder(icons.String(), copy.String());
	for (size_t i = 0; i < 2 && result == B_OK; i++) {
		BPath live;
		const BString kept = Join(mine.String(), kHdesktopFiles[i]);
		unlink(kept.String());
		if (SettingsFile(kHdesktopFiles[i], &live) && BEntry(live.Path()).Exists())
			result = CopyFile(live.Path(), kept.String());
	}
	if (result == B_OK)
		result = KeepTrackerIcons(true);
	if (result == B_OK)
		result = WriteAll(Join(mine.String(), "complete").String(), "", 0);
	return result;
}


// the state a kind had under "My icons", noted before a theme first changes it
static inline status_t
KeepKind(const char* kind)
{
	BString mine;
	if (!MineFolder(&mine))
		return B_ERROR;
	const BString file = Join(Join(mine.String(), "kinds").String(), TypeName(kind).String());
	if (BEntry(file.String()).Exists())
		return B_OK;
	BMessage state;
	ReadKindState(kind, &state);
	state.AddString("kind", kind);
	state.AddBool("installed", BMimeType(kind).IsInstalled());
	BFile out(file.String(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	return out.InitCheck() == B_OK ? state.Flatten(&out) : out.InitCheck();
}


// the user's own icons were kept whole (SaveMine finishes by noting that)
static inline bool
MineKept()
{
	BString mine;
	return MineFolder(&mine) && BEntry(Join(mine.String(), "complete").String()).Exists();
}


static inline status_t
RestoreMine()
{
	BString icons, mine;
	if (!IconsFolder(&icons) || !MineFolder(&mine))
		return B_ERROR;
	// without a whole copy, nothing is taken away
	if (!BEntry(Join(mine.String(), "complete").String()).Exists())
		return B_ENTRY_NOT_FOUND;
	status_t result = B_OK;
	// (the files first: the programs draw again as soon as the list of file types changes)
	EmptyFolder(icons.String());
	if (CopyFolder(Join(mine.String(), "SnakeIcons").String(), icons.String()) != B_OK)
		result = B_IO_ERROR;
	for (size_t i = 0; i < 2; i++) {
		BPath live;
		if (!SettingsFile(kHdesktopFiles[i], &live))
			continue;
		const BString kept = Join(mine.String(), kHdesktopFiles[i]);
		if (BEntry(kept.String()).Exists()) {
			if (CopyFile(kept.String(), live.Path()) != B_OK)
				result = B_IO_ERROR;
		} else
			unlink(live.Path());
	}
	if (BEntry(Join(mine.String(), kTrackerKept).String()).Exists()) {
		for (size_t i = 0; i < 2; i++) {
			BPath live;
			if (!SettingsFile(kTrackerFiles[i], &live))
				continue;
			const BString kept = Join(mine.String(), kTrackerFiles[i]);
			if (BEntry(kept.String()).Exists()) {
				if (CopyFile(kept.String(), live.Path()) != B_OK)
					result = B_IO_ERROR;
			} else
				unlink(live.Path());
		}
	}
	const BString kinds = Join(mine.String(), "kinds");
	const std::vector<BString> names = Names(kinds.String());
	for (size_t i = 0; i < names.size(); i++) {
		BFile in(Join(kinds.String(), names[i].String()).String(), B_READ_ONLY);
		BMessage state;
		const char* kind = NULL;
		if (in.InitCheck() == B_OK && state.Unflatten(&in) == B_OK && state.FindString("kind", &kind) == B_OK) {
			// a kind the list did not have is taken out of it again
			bool installed = true;
			if (state.FindBool("installed", &installed) == B_OK && !installed) {
				BMimeType added(kind);
				if (added.IsInstalled() && added.Delete() != B_OK)
					result = B_ERROR;
			} else if (ApplyKindState(kind, state) != B_OK)
				result = B_ERROR;
		} else
			result = B_ERROR;
	}
	return result;
}


// #pragma mark - applying


// a kind of file gets the theme's icon: SnakeTracker draws it at any size, other programs from the list of file types
static inline status_t
SetKind(const char* kind, const char* picture)
{
	std::vector<char> data;
	BString icons;
	if (!ReadAll(picture, data) || data.empty() || !IconsFolder(&icons) || KeepKind(kind) != B_OK)
		return B_ERROR;
	const BString name = TypeName(kind);
	// (SnakeTracker's own note of what was there, for its "Restore original")
	BString original = Join(icons.String(), name.String());
	original << ".original";
	if (!BEntry(original.String()).Exists()) {
		BMessage state;
		ReadKindState(kind, &state);
		BFile out(original.String(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
		if (out.InitCheck() != B_OK || state.Flatten(&out) != B_OK)
			return B_IO_ERROR;
	}
	const status_t result = WriteAll(Join(icons.String(), name.String()).String(), &data[0], data.size());
	if (result == B_OK)
		RegisterIcon(kind, &data[0], data.size());
		// (not fatal: an SVG picture can't be drawn where librsvg can't be loaded)
	return result;
}


// the name SnakeTracker gives a single folder's picture: a number made of its path
static inline BString
FolderName(const char* folder)
{
	uint64 hash = 14695981039346656037ULL;
	for (const char* c = folder; *c != '\0'; c++)
		hash = (hash ^ (uint8)*c) * 1099511628211ULL;
	char name[40];
	snprintf(name, sizeof(name), "folder-%08x%08x", (unsigned)(hash >> 32), (unsigned)hash);
	return BString(name);
}


static inline status_t
SetFolder(const char* folder, const char* picture)
{
	BString icons;
	if (!IconsFolder(&icons) || !BEntry(folder, true).IsDirectory())
		return B_ENTRY_NOT_FOUND;
	if (CopyFile(picture, Join(icons.String(), FolderName(folder).String()).String()) != B_OK)
		return B_IO_ERROR;
	const BString list = Join(icons.String(), "folders");
	std::vector<char> data;
	BString text("\n");
	if (ReadAll(list.String(), data) && !data.empty())
		text.Append(&data[0], (int32)data.size());
	BString line("\n");
	line << folder << "\n";
	if (text.FindFirst(line.String()) < 0) {
		if (text.Length() > 1 && text.ByteAt(text.Length() - 1) != '\n')
			text << "\n";
		text << folder << "\n";
	}
	text.Remove(0, 1);
	return WriteAll(list.String(), text.String(), text.Length());
}


static inline status_t
SetTrash(bool full, const char* picture)
{
	BString icons;
	BPath dock;
	if (!IconsFolder(&icons) || !SettingsFile(kHdesktopFiles[full ? 1 : 0], &dock))
		return B_ERROR;
	status_t result = CopyFile(picture, Join(icons.String(), full ? "trash-full" : "trash-empty").String());
	if (result == B_OK)
		result = CopyFile(picture, dock.Path());
	return result;
}


static inline bool
Has(const Theme& theme, const char* relative, BString* path)
{
	*path = Join(theme.path.String(), relative);
	return BEntry(path->String()).IsFile();
}


// writes the theme's icons; returns how many could not be
static inline int
Write(const Theme& theme)
{
	int failed = 0;
	BString picture;

	// pictures given to single lines of SnakeTracker's side panel make way as well, so that the lines show the theme's
	// icons ("My icons" brings them back)
	BString chosen;
	if (IconsFolder(&chosen)) {
		const std::vector<BString> files = Names(chosen.String());
		for (size_t i = 0; i < files.size(); i++) {
			if (files[i].StartsWith("side-") && unlink(Join(chosen.String(), files[i].String()).String()) != 0)
				failed++;
		}
	}

	// the kinds of files
	const std::vector<BString> supertypes = Names(theme.path.String());
	for (size_t i = 0; i < supertypes.size(); i++) {
		if (supertypes[i] == "tracker")
			continue;
		const BString folder = Join(theme.path.String(), supertypes[i].String());
		if (!BEntry(folder.String()).IsDirectory())
			continue;
		const std::vector<BString> subtypes = Names(folder.String());
		for (size_t k = 0; k < subtypes.size(); k++) {
			BString kind(supertypes[i]);
			// "supertype" names the kind of the whole group
			if (subtypes[k] != "supertype")
				kind << "/" << subtypes[k];
			if (BMimeType::IsValid(kind.String())
				&& SetKind(kind.String(), Join(folder.String(), subtypes[k].String()).String()) != B_OK)
				failed++;
		}
	}

	// every other kind of text, sound, video and picture the system knows takes the theme's icon for its group: a kind with
	// an icon of its own (or of its program) would keep that one. Programs' own kinds ("application") are left alone.
	static const char* const kGroups[4] = { "text", "audio", "video", "image" };
	for (int g = 0; g < 4; g++) {
		const BString group = Join(theme.path.String(), kGroups[g]);
		const BString general = Join(group.String(), "supertype");
		BMessage installed;
		if (!BEntry(general.String()).Exists() || BMimeType::GetInstalledTypes(kGroups[g], &installed) != B_OK)
			continue;
		const char* type;
		for (int32 i = 0; installed.FindString("types", i, &type) == B_OK; i++) {
			BString kind(type);
			kind.ToLower();
			const int32 slash = kind.FindFirst('/');
			if (slash < 0 || BEntry(Join(group.String(), kind.String() + slash + 1).String()).Exists())
				continue;
			if (SetKind(kind.String(), general.String()) != B_OK)
				failed++;
		}
	}

	// roles that are a kind of file; they come after, so that they count over a kind's file of the same name
	static const char* const kRoleKinds[][2] = {
		{ "tracker/folder", "application/x-vnd.be-directory" },
		{ "tracker/file", "application/octet-stream" },
		{ "tracker/bookmark", "application/x-vnd.be-bookmark" },
		{ "tracker/query", "application/x-vnd.be-query" },
		{ "tracker/query-template", "application/x-vnd.be-querytemplate" },
		{ "tracker/printer", "application/x-vnd.be-printer" },
		{ "tracker/person", "application/x-person" } };
	for (size_t i = 0; i < sizeof(kRoleKinds) / sizeof(kRoleKinds[0]); i++) {
		if (Has(theme, kRoleKinds[i][0], &picture) && SetKind(kRoleKinds[i][1], picture.String()) != B_OK)
			failed++;
	}

	// a theme's icon for Tracker itself: in the Deskbar and, in place of one chosen for the dock alone, in hDesktop
	if (Has(theme, "tracker/tracker", &picture)) {
		BPath tracker, dock;
		if (KeepTrackerIcons(false) != B_OK || !SettingsFile(kTrackerFiles[0], &tracker)
			|| CopyFile(picture.String(), tracker.Path()) != B_OK)
			failed++;
		else if (SettingsFile(kTrackerFiles[1], &dock))
			unlink(dock.Path());
	}

	if (Has(theme, "tracker/trash", &picture) && SetTrash(false, picture.String()) != B_OK)
		failed++;
	if (Has(theme, "tracker/trash-full", &picture) && SetTrash(true, picture.String()) != B_OK)
		failed++;

	// the system's folders, and those of the home folder; one without a picture of its own takes the folders' one
	BPath home;
	if (find_directory(B_USER_DIRECTORY, &home) == B_OK) {
		static const char* const kHome[][2] = {
			{ "", "dir_home" }, { "/config", "dir_config" }, { "/Desktop", "desktop" },
			{ "/Documents", "dir_documents" }, { "/Downloads", "dir_download" }, { "/Pictures", "dir_pictures" },
			{ "/queries", "dir_query" }, { "/mail", "dir_mail" }, { "/people", "dir_people" },
			{ "/Music", "" }, { "/Videos", "" }, { "/Screenshots", "" }, { "/Games", "" }, { "/Dev", "" },
			{ "/Development", "" } };
		for (size_t i = 0; i < sizeof(kHome) / sizeof(kHome[0]); i++) {
			BString folder(home.Path());
			folder << kHome[i][0];
			BString role("tracker/");
			role << kHome[i][1];
			const bool own = kHome[i][1][0] != '\0' && Has(theme, role.String(), &picture);
			if (!own && (kHome[i][0][0] == '\0' || !Has(theme, "tracker/folder", &picture)))
				continue;
			if (BEntry(folder.String(), true).IsDirectory() && SetFolder(folder.String(), picture.String()) != B_OK)
				failed++;
		}
	}
	static const char* const kSystem[][2] = {
		{ "/boot/system", "tracker/dir_beos" }, { "/boot/system/apps", "tracker/dir_apps" },
		{ "/boot/system/preferences", "tracker/dir_prefs" }, { "/boot/system/develop", "tracker/dir_develop" },
		{ "/boot/system/data/fonts", "tracker/dir_fonts" }, { "/", "tracker/disks" } };
	for (size_t i = 0; i < sizeof(kSystem) / sizeof(kSystem[0]); i++) {
		if (Has(theme, kSystem[i][1], &picture) && BEntry(kSystem[i][0], true).IsDirectory()
			&& SetFolder(kSystem[i][0], picture.String()) != B_OK)
			failed++;
	}

	// the disks that are mounted now
	BVolumeRoster roster;
	BVolume volume;
	while (roster.GetNextVolume(&volume) == B_OK) {
		BDirectory root;
		BEntry entry;
		BPath path;
		if (!volume.IsPersistent() || volume.GetRootDirectory(&root) != B_OK || root.GetEntry(&entry) != B_OK
			|| entry.GetPath(&path) != B_OK)
			continue;
		const char* role = volume.IsRemovable() && volume.IsReadOnly() ? "tracker/cd" : "tracker/harddisk";
		BVolume boot;
		if (roster.GetBootVolume(&boot) == B_OK && volume == boot && Has(theme, "tracker/boot", &picture))
			role = "tracker/boot";
		if (Has(theme, role, &picture) && SetFolder(path.Path(), picture.String()) != B_OK)
			failed++;
	}
	return failed;
}


// the icon the system came with for a kind: from the list of file types its own package installs
static inline bool
ReadStockState(const char* kind, BMessage* state)
{
	BPath path;
	BString name(kind);
	name.ToLower();
	if (find_directory(B_SYSTEM_DATA_DIRECTORY, &path) != B_OK || path.Append("mime_db") != B_OK
		|| path.Append(name.String()) != B_OK)
		return false;
	BNode node(path.Path());
	attr_info info;
	if (node.InitCheck() != B_OK || node.GetAttrInfo("META:ICON", &info) != B_OK || info.size <= 0
		|| info.size > 1024 * 1024)
		return false;
	std::vector<char> data((size_t)info.size);
	if (node.ReadAttr("META:ICON", info.type, 0, &data[0], data.size()) != (ssize_t)data.size())
		return false;
	state->AddData("vector", B_RAW_TYPE, &data[0], data.size(), false);
	return true;
}


// every kind gets the system's icon back, and nothing chosen for Tracker or hDesktop stays; returns how many could not
static inline int
WriteStock()
{
	BString icons;
	if (!IconsFolder(&icons))
		return 1;
	int failed = 0;
	BMessage types;
	BMimeType::GetInstalledTypes(&types);
	const char* kind;
	for (int32 i = 0; types.FindString("types", i, &kind) == B_OK; i++) {
		BMessage stock;
		bool known = ReadStockState(kind, &stock);
		if (!known) {
			// a program's own kind with a chosen icon: back to what it had before one was chosen
			BString original = Join(icons.String(), TypeName(kind).String());
			original << ".original";
			BFile in(original.String(), B_READ_ONLY);
			known = in.InitCheck() == B_OK && stock.Unflatten(&in) == B_OK;
		}
		if (!known)
			continue;
		BMessage now;
		ReadKindState(kind, &now);
		bool same = true;
		const char* const fields[3] = { "vector", "mini", "large" };
		for (int f = 0; f < 3 && same; f++) {
			const void* a = NULL;
			const void* b = NULL;
			ssize_t aSize = 0, bSize = 0;
			now.FindData(fields[f], B_RAW_TYPE, &a, &aSize);
			stock.FindData(fields[f], B_RAW_TYPE, &b, &bSize);
			same = aSize == bSize && (aSize == 0 || memcmp(a, b, aSize) == 0);
		}
		if (!same && (KeepKind(kind) != B_OK || ApplyKindState(kind, stock) != B_OK))
			failed++;
	}
	EmptyFolder(icons.String());
	// (Tracker's own icon again)
	if (KeepTrackerIcons(false) != B_OK)
		failed++;
	else {
		for (size_t i = 0; i < 2; i++) {
			BPath live;
			if (SettingsFile(kTrackerFiles[i], &live))
				unlink(live.Path());
		}
	}
	for (size_t i = 0; i < 2; i++) {
		BPath live;
		if (SettingsFile(kHdesktopFiles[i], &live))
			unlink(live.Path());
	}
	return failed;
}


static inline void
Tell(const char* signature)
{
	BMessenger messenger(signature);
	if (messenger.IsValid())
		messenger.SendMessage(kChanged);
}


static inline void
TellPrograms()
{
	Tell("application/x-vnd.Be-TRAK");
	Tell("application/x-vnd.Be-TSKB");
	Tell("application/x-vnd.hdesktop");
}


/*!	Applies the theme of that name; kStock brings back the system's icons, an empty name the user's own ones. \a _failed gets the number of
	icons that could not be written. Takes a moment: call it from a thread that may block.
*/
static inline status_t
Apply(const char* name, int* _failed = NULL)
{
	if (_failed != NULL)
		*_failed = 0;
	Theme theme;
	const bool stock = strcmp(name, kStock) == 0;
	if (name[0] != '\0' && !stock) {
		const std::vector<Theme> themes = List();
		bool found = false;
		for (size_t i = 0; i < themes.size(); i++) {
			if (themes[i].name == name) {
				theme = themes[i];
				found = true;
			}
		}
		if (!found)
			return B_ENTRY_NOT_FOUND;
	}

	// from the user's own icons, they are kept first; from a theme, they are put back first
	status_t result;
	bool lost = false;
	if (Current().Length() == 0) {
		if (name[0] == '\0')
			return B_OK;
		result = SaveMine();
	} else if (MineKept())
		result = RestoreMine();
	else {
		// A theme is noted as applied, but the user's own icons were never kept (the settings came from another
		// system without that folder, or it was removed): there is nothing to put back, and nothing is lost by going on.
		// "My icons" then means the system's icons.
		syslog(LOG_WARNING, "IconThemes: theme '%s' is noted, but no copy of the user's icons exists; going on without one\n",
			Current().String());
		lost = true;
		result = B_OK;
	}
	if (result != B_OK)
		return result;

	// noted before anything is changed, so that an interrupted change can still be undone
	result = SetCurrent(name);
	if (result == B_OK && (name[0] != '\0' || lost)) {
		// (a stock apply works on the kinds as they were under "My icons", which are put back above)
		const int failed = (stock || name[0] == '\0') ? WriteStock() : Write(theme);
		if (_failed != NULL)
			*_failed = failed;
	}
	TellPrograms();
	return result;
}

}	// namespace IconThemes


#endif	// ICON_THEME_H
