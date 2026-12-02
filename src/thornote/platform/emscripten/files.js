// Mirrors linked disk folders and files under Module.storageRoot, writes them back when storage syncs, and opens,
// saves and exports documents through the browser.
addToLibrary({
    $thornoteSynced__deps: ['$stringToNewUTF8', 'free', 'thornoteStorageSynced'],
    $thornoteSynced: function (callback, error) {
        var message = error ? stringToNewUTF8(String(error)) : 0;
        _thornoteStorageSynced(callback, message);
        if (message) _free(message);
    },

    $thornoteOpened__deps: ['$stringToNewUTF8', 'malloc', 'free', 'thornoteFilesOpened'],
    $thornoteOpened: function (callback, paths, error) {
        var names = paths.map(function (path) { return stringToNewUTF8(path); });
        var list = _malloc((names.length + 1) * 4) >>> 0;
        names.forEach(function (name, index) { HEAPU32[(list >>> 2) + index] = name; });
        HEAPU32[(list >>> 2) + names.length] = 0;
        var message = error ? stringToNewUTF8(String(error)) : 0;
        try { _thornoteFilesOpened(callback, list, message); }
        finally {
            names.forEach(function (name) { _free(name); });
            _free(list);
            if (message) _free(message);
        }
    },

    $thornoteLinks__deps: ['$FS', '$stringToNewUTF8', 'free', 'thornoteFilesChanged', 'thornoteFileWriting'],
    $thornoteLinks: function () {
        if (thornoteLinks.state !== undefined) return thornoteLinks.state;
        var root = Module['storageRoot'];
        if (!root) return thornoteLinks.state = null;
        var requests = [], touched = [];
        var fileLimit = 16 * 1024 * 1024, folderLimit = 4096;
        var links = [], work = Promise.resolve(), reconnecting = false;
        function exists(path) { return FS.analyzePath(path).exists; }
        function message(error) { return error && error.message ? error.message : String(error); }
        function queue(task) {
            var next = work.then(task);
            work = next.catch(function () {});
            return next;
        }
        async function persist() {
            var pending = requests.splice(0), failures = new Map(), general = '', wrote = false;
            for (var link of links.slice()) {
                try {
                    var local = mirrorFiles(link);
                    var changed = Object.keys(local).filter(function (relative) {
                        var known = link.files[relative];
                        return !known || (known.write === local[relative] && known.conflict !== local[relative]);
                    });
                    var removed = Object.keys(link.files).filter(function (relative) { return link.files[relative].remove && !(relative in local); });
                    if (!changed.length && !removed.length) continue;
                    if (!await permitted(link, false)) {
                        reconnect();
                        throw new Error('Click the page to allow saving to "' + linkName(link) + '" on disk');
                    }
                    var conflicts = [];
                    for (var relative of changed) {
                        var known = link.files[relative], disk = await diskFile(link, relative);
                        var missing = !disk && link.kind === 'directory';
                        var changedOnDisk = disk ? !known || known['missing'] || disk.lastModified !== known.modified : missing && known && known.modified !== undefined;
                        if (changedOnDisk && !(known && known.force && missing === !!known['missing'])) {
                            link.files[relative] = Object.assign({write: local[relative]}, known, {conflict: local[relative], force: false, 'missing': missing});
                            conflicts.push(relative || linkName(link));
                            continue;
                        }
                        var handle = await diskHandle(link, relative, true);
                        var writer = await handle.createWritable();
                        await writer.write(FS.readFile(mirrorPath(link, relative)));
                        await writer.close();
                        var record = {modified: (await handle.getFile()).lastModified, mtime: local[relative]}, latest = link.files[relative];
                        if (latest && latest.write !== record.mtime) record.write = latest.write;
                        if (latest && latest.remove && !exists(mirrorPath(link, relative))) record.remove = true;
                        link.files[relative] = record;
                    }
                    for (var relative of removed) {
                        var known = link.files[relative];
                        delete link.files[relative];
                        if (link.kind === 'file') continue;
                        var disk = await diskFile(link, relative);
                        if (disk && disk.lastModified === known.modified) {
                            var parts = relative.split('/'), directory = link.handle;
                            for (var i = 0; i + 1 < parts.length; ++i) directory = await directory.getDirectoryHandle(parts[i]);
                            await directory.removeEntry(parts[parts.length - 1]);
                        }
                    }
                    if (conflicts.length) {
                        await saveLinks();
                        throw new Error('Changed on disk in "' + linkName(link) + '": ' + conflicts.join(', '));
                    }
                    wrote = true;
                } catch (error) {
                    failures.set(link, message(error));
                    console.warn(message(error));
                }
            }
            links = links.filter(function (link) { return link.kind !== 'file' || exists(link.path); });
            if (wrote) await saveLinks().catch(function (error) { general = message(error); });
            var error = await new Promise(function (resolve) {
                try { FS.syncfs(false, resolve); }
                catch (failure) { resolve(failure); }
            });
            pending.forEach(function (entry) {
                var failed = entry.links.map(function (link) { return failures.get(link); }).filter(Boolean).join('; ');
                entry.done(error ? String(error) : failed || (entry.links.length ? general : ''));
            });
        }
        function textFile(name) { return /\.(md|txt)$/i.test(name); }
        function hidden(name, relative) { return relative === '' && name === '.tnote' ? false : name.charAt(0) === '.' || name === 'node_modules'; }
        function mirrorPath(link, relative) { return relative ? link.path + '/' + relative : link.path; }
        function modified(path) { return FS.stat(path).mtime.getTime(); }
        function writing(path) {
            var name = stringToNewUTF8(path), result = _thornoteFileWriting(name);
            _free(name);
            return !!result;
        }
        function uniquePath(directory, name) {
            var dot = name.lastIndexOf('.');
            var stem = dot > 0 ? name.slice(0, dot) : name, extension = dot > 0 ? name.slice(dot) : '';
            var path = directory + '/' + name;
            for (var number = 2; exists(path); ++number) path = directory + '/' + stem + ' (' + number + ')' + extension;
            return path;
        }
        function validName(name) { return name && name !== '.' && name !== '..' && !/[\/\\\x00-\x1f\x7f]/.test(name); }
        function checkFile(file) {
            if (!textFile(file.name)) throw new Error('Unsupported file: ' + file.name);
            if (file.size > fileLimit) throw new Error('File is too large: ' + file.name);
            if (!validName(file.name)) throw new Error('Invalid filename');
        }
        function mirrorFiles(link) {
            var result = {};
            if (link.kind === 'file') {
                if (exists(link.path)) result[''] = modified(link.path);
                return result;
            }
            (function walk(relative) {
                var directory = mirrorPath(link, relative);
                var names;
                try { names = FS.readdir(directory); } catch (error) { return; }
                names.forEach(function (name) {
                    if (name === '.' || name === '..' || hidden(name, relative)) return;
                    var child = relative ? relative + '/' + name : name;
                    try { FS.readdir(mirrorPath(link, child)); }
                    catch (error) {
                        if (textFile(name)) result[child] = modified(mirrorPath(link, child));
                        return;
                    }
                    walk(child);
                });
            })('');
            return result;
        }
        async function diskHandle(link, relative, create) {
            if (link.kind === 'file') return link.handle;
            var parts = relative.split('/'), directory = link.handle;
            for (var i = 0; i + 1 < parts.length; ++i) directory = await directory.getDirectoryHandle(parts[i], {create: create});
            return directory.getFileHandle(parts[parts.length - 1], {create: create});
        }
        async function diskFile(link, relative) {
            try { return await (await diskHandle(link, relative, false)).getFile(); }
            catch (error) {
                if (error.name === 'NotFoundError') return null;
                throw error;
            }
        }
        function linkName(link) { return link.handle.name; }
        async function permitted(link, request) {
            var options = {mode: 'readwrite'};
            if (await link.handle.queryPermission(options) === 'granted') return true;
            return request && await link.handle.requestPermission(options) === 'granted';
        }
        async function transact(mode, action) {
            var db = await new Promise(function (resolve, reject) {
                var request = indexedDB.open('thornote-links', 1);
                request.onupgradeneeded = function () { request.result.createObjectStore('links'); };
                request.onsuccess = function () { resolve(request.result); };
                request.onerror = function () { reject(request.error); };
            });
            try {
                return await new Promise(function (resolve, reject) {
                    var transaction = db.transaction('links', mode);
                    var request = action(transaction.objectStore('links'));
                    transaction.oncomplete = function () { resolve(request.result); };
                    transaction.onerror = function () { reject(transaction.error); };
                });
            } finally { db.close(); }
        }
        function saveLinks(list) {
            var value = (list || links).map(function (link) { return {path: link.path, handle: link.handle, kind: link.kind, files: link.files, version: 2}; });
            return transact('readwrite', function (store) { return store.put(value, root); });
        }
        function reconcile(link) {
            var local = mirrorFiles(link);
            Object.keys(link.files).forEach(function (relative) {
                var known = link.files[relative], mtime = local[relative];
                if (mtime === undefined) {
                    if (!known.remove) delete link.files[relative];
                } else if (known.mtime !== mtime && known.write !== mtime) {
                    if (link.version) delete known.modified;
                    else known.write = mtime;
                }
            });
        }
        function reconnect() {
            if (reconnecting) return;
            reconnecting = true;
            var events = ['pointerdown', 'keydown'];
            function grant() {
                events.forEach(function (name) { document.removeEventListener(name, grant, true); });
                reconnecting = false;
                (async function () {
                    for (var link of links)
                        if (!await permitted(link, false)) await permitted(link, true).catch(function () { return false; });
                })().then(refresh, function () {});
            }
            events.forEach(function (name) { document.addEventListener(name, grant, true); });
        }
        function locate(path) {
            try { path = FS.analyzePath(path).path || path; } catch (error) {}
            for (var link of links) {
                if (path === link.path) return {link: link, relative: ''};
                if (link.kind === 'directory' && path.startsWith(link.path + '/')) return {link: link, relative: path.slice(link.path.length + 1)};
            }
            return null;
        }
        function conflicted(path) {
            var found = locate(path), known = found && found.link.files[found.relative];
            return !!known && known.conflict !== undefined;
        }
        function removed(path) {
            var found = locate(path), known = found && found.link.files[found.relative];
            return !!found && found.link.kind === 'directory' && (!exists(path) || !!(known && known['missing']));
        }
        function touch(path) {
            var found = locate(path);
            if (found && touched.indexOf(found.link) < 0) touched.push(found.link);
            return found;
        }
        function write(path) {
            var found = touch(path), known = found && found.link.files[found.relative];
            if (!known) return;
            known.write = modified(path);
            queue(function () { return saveLinks(); }).catch(function () {});
        }
        function remove(path) {
            var found = touch(path), known = found && found.link.files[found.relative];
            if (!known) return;
            known.remove = true;
            queue(function () { return saveLinks(); }).catch(function () {});
        }
        function linkedFolder(path) {
            try { path = FS.analyzePath(path).path || path; } catch (error) {}
            return links.find(function (link) { return link.kind === 'directory' && link.path === path; });
        }
        function unsynced(link) {
            var local = mirrorFiles(link);
            return Object.keys(local).some(function (relative) {
                var known = link.files[relative];
                return !known || known.write === local[relative];
            }) || Object.keys(link.files).some(function (relative) { return link.files[relative].remove && !(relative in local); });
        }
        function erase(path) {
            if (!FS.isDir(FS.stat(path).mode)) return FS.unlink(path);
            FS.readdir(path).forEach(function (name) {
                if (name !== '.' && name !== '..') erase(path + '/' + name);
            });
            FS.rmdir(path);
        }
        function detach(link, done) {
            queue(async function () {
                var rest = links.filter(function (other) { return other !== link; });
                await saveLinks(rest);
                links = rest;
                if (exists(link.path)) erase(link.path);
            }).then(function () { sync(done); }, function (error) { done(message(error)); });
        }
        function unlinkFolder(path, save, done) {
            var link = linkedFolder(path);
            if (!link) return done('');
            if (!save) return detach(link, done);
            sync(function (error) {
                if (links.indexOf(link) < 0) return done('');
                if (!unsynced(link)) return detach(link, done);
                if (error) return done(error);
                var conflicts = Object.keys(link.files).filter(function (relative) { return link.files[relative].conflict !== undefined; });
                done(conflicts.length ? 'Changed on disk in "' + linkName(link) + '": ' + conflicts.join(', ') : 'Some notes in "' + linkName(link) + '" could not be saved to disk');
            }, link);
        }
        function resolve(path, overwrite, done) {
            var gone = false;
            queue(async function () {
                var found = locate(path);
                if (!found) return;
                var link = found.link, relative = found.relative;
                if (overwrite) {
                    link.files[relative] = Object.assign({}, link.files[relative], {force: true, conflict: undefined});
                } else {
                    if (!await permitted(link, false)) {
                        reconnect();
                        throw new Error('Click the page to allow reading "' + linkName(link) + '" from disk');
                    }
                    var file = await diskFile(link, relative), target = mirrorPath(link, relative);
                    if (file) {
                        FS.writeFile(target, new Uint8Array(await file.arrayBuffer()));
                        FS.utime(target, file.lastModified, file.lastModified);
                        link.files[relative] = {modified: file.lastModified, mtime: modified(target)};
                    } else {
                        if (exists(target)) FS.unlink(target);
                        delete link.files[relative];
                        gone = true;
                    }
                }
                await saveLinks();
            }).then(function () {
                sync(done);
                if (gone) _thornoteFilesChanged();
            }, function (error) { done(message(error)); });
        }
        async function refreshLink(link) {
            if (!await permitted(link, false)) {
                reconnect();
                return false;
            }
            if (link.kind === 'file' && !await diskFile(link, '')) {
                link.gone = true;
                return true;
            }
            if (link.kind === 'directory') FS.mkdirTree(link.path + '/.tnote/trash');
            var disk = {}, changed = false, count = 0;
            if (link.kind === 'file') disk[''] = link.handle;
            else await (async function walk(directory, relative) {
                for await (var entry of directory.values()) {
                    if (hidden(entry.name, relative) || count >= folderLimit) continue;
                    var child = relative ? relative + '/' + entry.name : entry.name;
                    if (entry.kind === 'directory') await walk(entry, child);
                    else if (textFile(entry.name) && validName(entry.name)) {
                        disk[child] = entry;
                        ++count;
                    }
                }
            })(link.handle, '');
            for (var relative in disk) {
                var file;
                try { file = await disk[relative].getFile(); }
                catch (error) {
                    if (error.name === 'NotFoundError') continue;
                    throw error;
                }
                var known = link.files[relative], path = mirrorPath(link, relative);
                if (known && known.modified === file.lastModified && exists(path) && known.mtime === modified(path)) continue;
                if (file.size > fileLimit) continue;
                var bytes = new Uint8Array(await file.arrayBuffer());
                if (writing(path) || (exists(path) ? !known || known.write === modified(path) : known && known.remove)) continue;
                FS.mkdirTree(path.slice(0, path.lastIndexOf('/')));
                FS.writeFile(path, bytes);
                FS.utime(path, file.lastModified, file.lastModified);
                link.files[relative] = {modified: file.lastModified, mtime: modified(path)};
                changed = true;
            }
            for (var relative of Object.keys(link.files)) {
                if (relative in disk) continue;
                var path = mirrorPath(link, relative);
                if (writing(path)) continue;
                if (exists(path)) {
                    if (modified(path) === link.files[relative].write) continue;
                    FS.unlink(path);
                }
                delete link.files[relative];
                changed = true;
            }
            return changed;
        }
        function refresh() {
            return queue(async function () {
                var changed = false;
                for (var link of links) {
                    try { changed = await refreshLink(link) || changed; }
                    catch (error) { console.warn('Could not refresh "' + linkName(link) + '"', error); }
                }
                links = links.filter(function (link) { return !link.gone; });
                if (changed) await saveLinks();
                return changed;
            }).then(function (changed) {
                if (!changed) return;
                sync(function () {});
                _thornoteFilesChanged();
            }, function () {});
        }
        function sync(done, link) {
            if (link && touched.indexOf(link) < 0) touched.push(link);
            requests.push({done: done, links: touched});
            touched = [];
            if (requests.length === 1) queue(persist);
        }
        function pick(open, attach, noun, done) {
            open().then(function (picked) {
                queue(async function () {
                    var paths = await attach(picked);
                    await saveLinks();
                    return paths;
                }).then(function (paths) {
                    sync(function (error) { done(error ? [] : paths, error ? 'Could not save ' + noun + ': ' + error : ''); });
                }, function (error) { done([], 'Could not open ' + noun + ': ' + message(error)); });
            }, function (error) { done([], error.name === 'AbortError' ? '' : 'Could not open ' + noun + ': ' + error.message); });
        }
        async function linked(handle, kind) {
            for (var link of links)
                if (link.kind === kind && await link.handle.isSameEntry(handle)) {
                    link.handle = handle;
                    await refreshLink(link);
                    return link;
                }
            return null;
        }
        function chooseFolder(done) {
            pick(function () { return window.showDirectoryPicker({id: 'thornote', mode: 'readwrite'}); }, async function (handle) {
                var link = await linked(handle, 'directory');
                if (!link) {
                    FS.mkdirTree(root + '/folders');
                    link = {path: uniquePath(root + '/folders', validName(handle.name) ? handle.name : 'Folder'), handle: handle, kind: 'directory', files: {}};
                    FS.mkdirTree(link.path + '/.tnote/trash');
                    links.push(link);
                    await refreshLink(link);
                }
                return [link.path];
            }, 'folder', done);
        }
        function openFiles(done) {
            if (window.showOpenFilePicker) return pick(function () { return window.showOpenFilePicker({multiple: true, types: [{description: 'Text', accept: {'text/plain': ['.txt', '.md']}}]}); }, async function (handles) {
                var paths = [];
                for (var handle of handles) {
                    var link = await linked(handle, 'file');
                    if (!link) {
                        var file = await handle.getFile();
                        checkFile(file);
                        FS.mkdirTree(root + '/notes');
                        link = {path: uniquePath(root + '/notes', file.name), handle: handle, kind: 'file', files: {}};
                        FS.writeFile(link.path, new Uint8Array(await file.arrayBuffer()));
                        FS.utime(link.path, file.lastModified, file.lastModified);
                        link.files[''] = {modified: file.lastModified, mtime: modified(link.path)};
                        links.push(link);
                    }
                    paths.push(link.path);
                }
                return paths;
            }, 'files', done);
            var input = document.createElement('input');
            input.type = 'file';
            input.accept = '.txt,.md';
            input.multiple = true;
            input.hidden = true;
            document.body.appendChild(input);
            input.addEventListener('cancel', function () {
                input.remove();
                done([], '');
            }, {once: true});
            input.addEventListener('change', async function () {
                var files = Array.from(input.files);
                input.remove();
                if (!files.length) return done([], '');
                try {
                    var contents = await Promise.all(files.map(function (file) {
                        checkFile(file);
                        return file.arrayBuffer();
                    }));
                    var directory = root + '/notes';
                    FS.mkdirTree(directory);
                    var paths = files.map(function (file, index) {
                        var path = uniquePath(directory, file.name);
                        FS.writeFile(path, new Uint8Array(contents[index]));
                        return path;
                    });
                    sync(function (error) { done(error ? [] : paths, error ? 'Could not save imported files: ' + error : ''); });
                } catch (error) { done([], 'Could not import files: ' + error.message); }
            }, {once: true});
            try { input.click(); }
            catch (error) {
                input.remove();
                done([], 'Could not open file picker: ' + error.message);
            }
        }
        function savePath(suggested) {
            var name = suggested.slice(suggested.lastIndexOf('/') + 1);
            while (true) {
                name = window.prompt('Save document in this browser', name);
                if (name === null) return null;
                name = name.trim();
                if (!validName(name)) {
                    window.alert('Enter a filename without path separators.');
                    continue;
                }
                var path = root + '/notes/' + name;
                if (!exists(path) || window.confirm('Replace "' + name + '"?')) return path;
            }
        }
        window.addEventListener('focus', function () {
            if (links.length) refresh();
        });
        queue(async function () {
            try { links = ((await transact('readonly', function (store) { return store.get(root); })) || []).filter(function (link) { return exists(link.path); }); }
            catch (error) { links = []; }
            links.forEach(reconcile);
        }).then(function () {
            if (links.length) refresh();
        });
        return thornoteLinks.state = {sync: sync, write: write, remove: remove, locate: locate, linkedFolder: linkedFolder, unsynced: unsynced, unlinkFolder: unlinkFolder, conflicted: conflicted, removed: removed, resolve: resolve, chooseFolder: chooseFolder, openFiles: openFiles, savePath: savePath};
    },

    thornoteFilesWatch__deps: ['$thornoteLinks'],
    thornoteFilesWatch: function () {
        thornoteLinks();
    },

    thornoteSync__deps: ['$thornoteLinks', '$thornoteSynced'],
    thornoteSync: function (callback) {
        var links = thornoteLinks();
        if (!links) return thornoteSynced(callback, 'Browser storage is unavailable');
        links.sync(function (error) { thornoteSynced(callback, error); });
    },

    thornoteWrite__deps: ['$thornoteLinks', '$UTF8ToString'],
    thornoteWrite: function (path) {
        var links = thornoteLinks();
        if (links) links.write(UTF8ToString(path));
    },

    thornoteRemove__deps: ['$thornoteLinks', '$UTF8ToString'],
    thornoteRemove: function (path) {
        var links = thornoteLinks();
        if (links) links.remove(UTF8ToString(path));
    },

    thornoteConflicted__deps: ['$thornoteLinks', '$UTF8ToString'],
    thornoteConflicted: function (path) {
        var links = thornoteLinks();
        return !!links && links.conflicted(UTF8ToString(path));
    },

    thornoteRemoved__deps: ['$thornoteLinks', '$UTF8ToString'],
    thornoteRemoved: function (path) {
        var links = thornoteLinks();
        return !!links && links.removed(UTF8ToString(path));
    },

    thornoteLinked__deps: ['$thornoteLinks', '$UTF8ToString'],
    thornoteLinked: function (path) {
        var links = thornoteLinks();
        return !!links && !!links.locate(UTF8ToString(path));
    },

    thornoteLinkedFolder__deps: ['$thornoteLinks', '$UTF8ToString'],
    thornoteLinkedFolder: function (path) {
        var links = thornoteLinks();
        return !!links && !!links.linkedFolder(UTF8ToString(path));
    },

    thornoteUnsynced__deps: ['$thornoteLinks', '$UTF8ToString'],
    thornoteUnsynced: function (path) {
        var links = thornoteLinks(), link = links && links.linkedFolder(UTF8ToString(path));
        return !!link && links.unsynced(link);
    },

    thornoteUnlinkFolder__deps: ['$thornoteLinks', '$thornoteSynced', '$UTF8ToString'],
    thornoteUnlinkFolder: function (callback, path, save) {
        var links = thornoteLinks();
        if (!links) return thornoteSynced(callback, '');
        links.unlinkFolder(UTF8ToString(path), !!save, function (error) { thornoteSynced(callback, error); });
    },

    thornoteResolveConflict__deps: ['$thornoteLinks', '$thornoteSynced', '$UTF8ToString'],
    thornoteResolveConflict: function (callback, path, overwrite) {
        var links = thornoteLinks();
        if (!links) return thornoteSynced(callback, '');
        links.resolve(UTF8ToString(path), !!overwrite, function (error) { thornoteSynced(callback, error); });
    },

    thornoteFoldersAvailable__deps: ['$thornoteLinks'],
    thornoteFoldersAvailable: function () {
        return !!thornoteLinks() && !!window.showDirectoryPicker;
    },

    thornoteChooseFolder__deps: ['$thornoteLinks', '$thornoteOpened'],
    thornoteChooseFolder: function (callback) {
        thornoteLinks().chooseFolder(function (paths, error) { thornoteOpened(callback, paths, error); });
    },

    thornoteOpenFiles__deps: ['$thornoteLinks', '$thornoteOpened'],
    thornoteOpenFiles: function (callback) {
        var links = thornoteLinks();
        if (!links) return thornoteOpened(callback, [], 'Browser file import is unavailable');
        links.openFiles(function (paths, error) { thornoteOpened(callback, paths, error); });
    },

    thornoteSavePath__deps: ['$thornoteLinks', '$UTF8ToString', '$stringToNewUTF8'],
    thornoteSavePath: function (suggested, length) {
        var links = thornoteLinks();
        var path = links && links.savePath(UTF8ToString(suggested, length));
        return path ? stringToNewUTF8(path) : 0;
    },

    thornoteExport__deps: ['$UTF8ToString'],
    thornoteExport: function (name, nameLength, text, length) {
        name = UTF8ToString(name, nameLength);
        var bytes = HEAPU8.slice(text >>> 0, (text >>> 0) + (length >>> 0));
        (async function () {
            if (window.showSaveFilePicker) {
                try {
                    var handle = await window.showSaveFilePicker({suggestedName: name});
                    var writer = await handle.createWritable();
                    await writer.write(bytes);
                    await writer.close();
                    return;
                } catch (error) {
                    if (error.name === 'AbortError') return;
                    if (error.name !== 'SecurityError' && error.name !== 'NotAllowedError') throw error;
                }
            }
            var url = URL.createObjectURL(new Blob([bytes], {type: 'text/plain;charset=utf-8'}));
            var link = document.createElement('a');
            link.href = url;
            link.download = name;
            document.body.appendChild(link);
            link.click();
            link.remove();
            setTimeout(function () { URL.revokeObjectURL(url); }, 60000);
        })().catch(function (error) { window.alert('Could not export document: ' + error.message); });
    },
});
