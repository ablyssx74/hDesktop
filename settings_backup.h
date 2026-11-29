// A backup of hDesktop's settings and chosen icons in one file ("Back up settings" and "Restore settings" in the
// configuration window).
//
// The file is a flattened BMessage of "file" messages: a name in the settings folder, and the file's bytes. A restore is
// left waiting (the chosen file is copied to kPending) and put back when hDesktop next starts, before it reads its
// settings: the running one saves its own as it goes, which would go over what was put there.
#ifndef HDESKTOP_SETTINGS_BACKUP_H
#define HDESKTOP_SETTINGS_BACKUP_H

#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Message.h>
#include <Path.h>
#include <String.h>
#include <StringList.h>

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

namespace SettingsBackup {

static const uint32 kFileWhat = 'HdBk';
static const off_t kLargestFile = 8 * 1024 * 1024;
static const char* const kPending = "hdesktop_restore_pending";
static const char* const kBefore = "hdesktop_before_restore.hdbackup";

static const char* const kFiles[] = { "hdesktop_settings", "hdesktop_leaf_icon", "hdesktop_tracker_icon",
    "hdesktop_trash_empty_icon", "hdesktop_trash_full_icon" };

static inline bool SettingsPath(const char* name, BPath& path) {
    return find_directory(B_USER_SETTINGS_DIRECTORY, &path, true) == B_OK && path.Append(name) == B_OK;
}

// Whether a backup may hold a file of that name: one of hDesktop's, nothing else. (The "docked" ones are the pictures of
// Windows programs kept in the dock.)
static inline bool IsOurFile(const BString& name) {
    for (const char* file : kFiles)
        if (name == file) return true;
    return name.StartsWith("hdesktop_docked_") && name.EndsWith(".wicn") && name.FindFirst('/') < 0;
}

// The names of hDesktop's files that are there.
static inline void PresentFiles(BStringList& names) {
    BPath folder;
    if (find_directory(B_USER_SETTINGS_DIRECTORY, &folder, true) != B_OK) return;
    BDirectory directory(folder.Path());
    BEntry entry;
    char name[B_FILE_NAME_LENGTH];
    while (directory.InitCheck() == B_OK && directory.GetNextEntry(&entry, false) == B_OK)
        if (entry.IsFile() && entry.GetName(name) == B_OK && IsOurFile(name)) names.Add(name);
}

static inline status_t Save(const char* path) {
    BMessage backup(kFileWhat);
    backup.AddInt32("version", 1);
    BStringList names;
    PresentFiles(names);
    for (int32 i = 0; i < names.CountStrings(); ++i) {
        BPath source;
        if (!SettingsPath(names.StringAt(i).String(), source)) return B_ERROR;
        BFile file(source.Path(), B_READ_ONLY);
        off_t length = 0;
        if (file.InitCheck() != B_OK || file.GetSize(&length) != B_OK || length > kLargestFile) return B_IO_ERROR;
        void* data = malloc(length > 0 ? static_cast<size_t>(length) : 1);
        if (data == nullptr) return B_NO_MEMORY;
        const bool read = file.Read(data, static_cast<size_t>(length)) == static_cast<ssize_t>(length);
        BMessage entry;
        entry.AddString("name", names.StringAt(i));
        if (read && length > 0) entry.AddData("data", B_RAW_TYPE, data, static_cast<ssize_t>(length), false);
        free(data);
        if (!read) return B_IO_ERROR;
        backup.AddMessage("file", &entry);
    }
    BFile out(path, B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
    const status_t result = out.InitCheck();
    return result != B_OK ? result : backup.Flatten(&out);
}

static inline status_t Load(const char* path, BMessage& backup) {
    BFile file(path, B_READ_ONLY);
    off_t length = 0;
    if (file.InitCheck() != B_OK) return file.InitCheck();
    if (file.GetSize(&length) != B_OK || length > 64 * 1024 * 1024 || backup.Unflatten(&file) != B_OK
        || backup.what != kFileWhat || backup.GetInt32("version", 0) != 1) return B_BAD_DATA;
    return B_OK;
}

// The settings and chosen icons become those of the backup.
static inline status_t Apply(const BMessage& backup) {
    BStringList names;
    PresentFiles(names);
    for (int32 i = 0; i < names.CountStrings(); ++i) {
        BPath path;
        if (SettingsPath(names.StringAt(i).String(), path)) unlink(path.Path());
    }
    status_t result = B_OK;
    BMessage entry;
    for (int32 i = 0; backup.FindMessage("file", i, &entry) == B_OK; ++i) {
        const BString name(entry.GetString("name", ""));
        BPath path;
        if (!IsOurFile(name) || !SettingsPath(name.String(), path)) continue;
        const void* data = nullptr;
        ssize_t size = 0;
        if (entry.FindData("data", B_RAW_TYPE, &data, &size) != B_OK) size = 0;
        BFile out(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
        if (out.InitCheck() != B_OK || (size > 0 && out.Write(data, size) != size)) result = B_IO_ERROR;
    }
    return result;
}

// Leaves a loaded backup waiting for the next start, after keeping what is there now.
static inline status_t LeaveWaiting(const BMessage& backup) {
    BPath before, pending;
    if (!SettingsPath(kBefore, before) || !SettingsPath(kPending, pending)) return B_ERROR;
    status_t result = Save(before.Path());
    if (result != B_OK) return result;
    BFile out(pending.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
    result = out.InitCheck();
    return result != B_OK ? result : backup.Flatten(&out);
}

// At the start: puts back a backup that is waiting. (It is taken away whatever comes of it, so that a bad one does not
// stay for every start.)
static inline void ApplyWaiting() {
    BPath pending;
    if (!SettingsPath(kPending, pending) || !BEntry(pending.Path()).Exists()) return;
    BMessage backup;
    if (Load(pending.Path(), backup) == B_OK) Apply(backup);
    unlink(pending.Path());
}

}   // namespace SettingsBackup

#endif // HDESKTOP_SETTINGS_BACKUP_H
