/** @externs */

/** @record */
function ThorNoteFS() {}
ThorNoteFS.prototype.mkdir;
ThorNoteFS.prototype.writeFile;
ThorNoteFS.prototype.readFile;
ThorNoteFS.prototype.mkdirTree;
ThorNoteFS.prototype.mount;
ThorNoteFS.prototype.syncfs;
ThorNoteFS.prototype.symlink;
ThorNoteFS.prototype.analyzePath;
ThorNoteFS.prototype.unlink;
ThorNoteFS.prototype.rename;
ThorNoteFS.prototype.stat;
ThorNoteFS.prototype.utime;
ThorNoteFS.prototype.readdir;

// MEMFS also accesses these attributes by their string names in setattr.
/** @record */
function ThorNoteFileStat() {}
ThorNoteFileStat.prototype.atime;
ThorNoteFileStat.prototype.mtime;
ThorNoteFileStat.prototype.ctime;

/** @record */
function ThorNoteFSPath() {}
ThorNoteFSPath.prototype.exists;
ThorNoteFSPath.prototype.path;

/** @record */
function ThorNoteFSOptions() {}
ThorNoteFSOptions.prototype.canOwn;

// Linked folders and files persist in IndexedDB, so their fields keep their names across builds.
/** @record */
function ThorNoteLink() {}
ThorNoteLink.prototype.path;
ThorNoteLink.prototype.handle;
ThorNoteLink.prototype.kind;
ThorNoteLink.prototype.files;
ThorNoteLink.prototype.version;

/** @record */
function ThorNoteLinkedFile() {}
ThorNoteLinkedFile.prototype.modified;
ThorNoteLinkedFile.prototype.mtime;
ThorNoteLinkedFile.prototype.conflict;
ThorNoteLinkedFile.prototype.force;
ThorNoteLinkedFile.prototype.write;
ThorNoteLinkedFile.prototype.remove;

/** @record */
function ThorNoteFileSystemHandle() {}
ThorNoteFileSystemHandle.prototype.queryPermission;
ThorNoteFileSystemHandle.prototype.requestPermission;
ThorNoteFileSystemHandle.prototype.isSameEntry;
ThorNoteFileSystemHandle.prototype.getFile;
ThorNoteFileSystemHandle.prototype.createWritable;
ThorNoteFileSystemHandle.prototype.getFileHandle;
ThorNoteFileSystemHandle.prototype.getDirectoryHandle;
ThorNoteFileSystemHandle.prototype.removeEntry;
ThorNoteFileSystemHandle.prototype.values;

/** @record */
function ThorNotePickerOptions() {}
ThorNotePickerOptions.prototype.id;
ThorNotePickerOptions.prototype.mode;
ThorNotePickerOptions.prototype.create;
ThorNotePickerOptions.prototype.multiple;
ThorNotePickerOptions.prototype.types;
ThorNotePickerOptions.prototype.description;
ThorNotePickerOptions.prototype.accept;
ThorNotePickerOptions.prototype.suggestedName;

Window.prototype.showDirectoryPicker;
Window.prototype.showOpenFilePicker;
Window.prototype.showSaveFilePicker;
