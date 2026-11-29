(function () {
    window.ThorNoteStorage = function (module, notes, settings, sample, theme, layout) {
        var fs = module.FS;
        var root = '/persist/' + encodeURIComponent(location.pathname + '|' + sample + '|' + (theme || 'default') + '|' + layout);
        var requests = [];
        var fileLimit = 16 * 1024 * 1024, folderLimit = 4096;
        var links = [], work = Promise.resolve(), reconnecting = false;
        function exists(path) { return fs.analyzePath(path).exists; }
        function message(error) { return error && error.message ? error.message : String(error); }
        function queue(task) {
            var next = work.then(task);
            work = next.catch(function () {});
            return next;
        }
        async function persist() {
            var pending = requests.splice(0), errors = [], wrote = false;
            for (var link of links.slice()) {
                try {
                    var local = mirrorFiles(link);
                    var changed = Object.keys(local).filter(function (relative) {
                        var known = link.files[relative];
                        return !known || (known.mtime !== local[relative] && known.conflict !== local[relative]);
                    });
                    var removed = Object.keys(link.files).filter(function (relative) { return !(relative in local); });
                    if (!changed.length && !removed.length) continue;
                    if (!await permitted(link, false)) {
                        reconnect();
                        throw new Error('Click the page to allow saving to "' + linkName(link) + '" on disk');
                    }
                    var conflicts = [];
                    for (var relative of changed) {
                        var known = link.files[relative], disk = await diskFile(link, relative);
                        if (disk && (!known || (disk.lastModified !== known.modified && !known.force))) {
                            link.files[relative] = Object.assign({}, known, {conflict: local[relative]});
                            conflicts.push(relative || linkName(link));
                            continue;
                        }
                        var handle = await diskHandle(link, relative, true);
                        var writer = await handle.createWritable();
                        await writer.write(fs.readFile(mirrorPath(link, relative)));
                        await writer.close();
                        link.files[relative] = {modified: (await handle.getFile()).lastModified, mtime: local[relative]};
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
                } catch (error) { errors.push(message(error)); }
            }
            links = links.filter(function (link) { return link.kind !== 'file' || exists(link.path); });
            if (wrote) await saveLinks().catch(function (error) { errors.push(message(error)); });
            var linkError = errors.join('; ');
            var error = await new Promise(function (resolve) {
                try { fs.syncfs(false, resolve); }
                catch (failure) { resolve(failure); }
            });
            pending.forEach(function (entry) { entry.done(error ? String(error) : entry.links ? linkError : ''); });
        }
        function textFile(name) { return /\.(md|txt)$/i.test(name); }
        function hidden(name, relative) { return relative === '' && name === '.tnote' ? false : name.charAt(0) === '.' || name === 'node_modules'; }
        function mirrorPath(link, relative) { return relative ? link.path + '/' + relative : link.path; }
        function modified(path) { return fs.stat(path).mtime.getTime(); }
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
                try { names = fs.readdir(directory); } catch (error) { return; }
                names.forEach(function (name) {
                    if (name === '.' || name === '..' || hidden(name, relative)) return;
                    var child = relative ? relative + '/' + name : name;
                    try { fs.readdir(mirrorPath(link, child)); }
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
        function saveLinks() {
            var value = links.map(function (link) { return {path: link.path, handle: link.handle, kind: link.kind, files: link.files}; });
            return transact('readwrite', function (store) { return store.put(value, root); });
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
            try { path = fs.analyzePath(path).path || path; } catch (error) {}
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
        function resolve(path, overwrite, done) {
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
                    if (!file) throw new Error('The file was removed from disk');
                    fs.writeFile(target, new Uint8Array(await file.arrayBuffer()));
                    fs.utime(target, file.lastModified, file.lastModified);
                    link.files[relative] = {modified: file.lastModified, mtime: modified(target)};
                }
                await saveLinks();
            }).then(function () { sync(function (error) { done(error ? String(error) : ''); }); }, function (error) { done(message(error)); });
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
            if (link.kind === 'directory') fs.mkdirTree(link.path + '/.tnote/trash');
            var local = mirrorFiles(link), disk = {}, changed = false, count = 0;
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
                if (known && known.modified === file.lastModified) continue;
                if (relative in local && (!known || known.mtime !== local[relative])) continue;
                if (file.size > fileLimit) continue;
                fs.mkdirTree(path.slice(0, path.lastIndexOf('/')));
                fs.writeFile(path, new Uint8Array(await file.arrayBuffer()));
                fs.utime(path, file.lastModified, file.lastModified);
                link.files[relative] = {modified: file.lastModified, mtime: modified(path)};
                changed = true;
            }
            for (var relative of Object.keys(link.files)) {
                if (relative in disk) continue;
                if (local[relative] === link.files[relative].mtime) fs.unlink(mirrorPath(link, relative));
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
                if (module._thornoteFilesChanged) module._thornoteFilesChanged();
            }, function () {});
        }
        window.addEventListener('focus', function (event) {
            if (links.length) refresh();
        });
        function sync(done, links) {
            requests.push({done: done, links: !!links});
            if (requests.length === 1) queue(persist);
        }
        function save(done) { sync(done, true); }
        async function installNotes() {
            var config = '/settings/settings.conf';
            var sessionPath = '/settings/session/session.conf';
            var session = exists(sessionPath) ? fs.readFile(sessionPath, {encoding: 'utf8'}) : '';
            var preferences = exists(config) ? fs.readFile(config, {encoding: 'utf8'}) : settings;
            var marker = '/settings/sample-renames.json';
            var renamed = exists(marker) ? JSON.parse(fs.readFile(marker, {encoding: 'utf8'})) : {};
            var changed = false;
            var previousHashes = {
                'Multilingual.md': ['ca7f6d87e23db41ce7e6c06421737cd98787339fa35beb262840b9bc797c1d96', '3bb5a9e5acd77d9dbcc4d3ee591cb96a993204cee6eaf65662d6acc16d7c4e32'],
                'Keyboard.md': ['ac4e06515b4f74c00bb4573d3685bb330c0d51a05d19a1ab991bd7741f030feb', '5afb9729a0d5192185ac10ab57b9b014f248a03724ea09c20bfeb21173ab66f7'],
                'Markdown.md': ['2eb571d754e0edf97b8947c0d470289a64321f245f775d2753ff0d94fb89a7b4']
            };
            async function refreshShippedText(note, path, old) {
                var hashes = previousHashes[note.previous];
                if (!hashes || !crypto.subtle) return;
                var stat = fs.stat(path);
                if (stat.size >= 4096) return;
                var bytes = fs.readFile(path);
                if (new TextDecoder().decode(bytes) === note.text) return;
                var digest = new Uint8Array(await crypto.subtle.digest('SHA-256', bytes));
                var hash = Array.from(digest, function (b) { return b.toString(16).padStart(2, '0'); }).join('');
                if (!hashes.includes(hash)) return;
                var dirty = session.split('\n').some(function (line) {
                    var record = /^document \d+ "[0-9a-f]+" "([^"]+)" "(?:\\.|[^"\\])*" \d+ \d+ \d+ \d+ (\d+) (\d+)/.exec(line);
                    return record && (record[2] === '1' || record[3] === '1') &&
                        [old, root + old, path, root + path].includes(record[1]);
                });
                if (dirty) return;
                fs.writeFile(path, note.text);
                // IDBFS detects changes by mtime. Keep the guide in its reading-order slot.
                var modified = stat.mtime.getTime() + 1;
                fs.utime(path, modified, modified);
            }
            // Install the highest number first. A newest-first listing then follows reading order.
            var installedAt = exists(marker) ? fs.stat(marker).mtime.getTime() : Date.now();
            for (var i = notes.length - 1; i >= 0; --i) {
                var note = notes[i], path = '/notes/' + note.name, old = '/notes/' + note.previous;
                var firstInstall = !Object.hasOwn(renamed, note.previous);
                if (firstInstall) {
                    renamed[note.previous] = null;
                    changed = true;
                }
                if (exists(path)) {
                    if (!firstInstall && note.previous === 'Multilingual.md') await refreshShippedText(note, path, old);
                    continue;
                }
                if (firstInstall && exists(old)) {
                    fs.rename(old, path);
                    renamed[note.previous] = note.name;
                    ['', root].forEach(function (prefix) {
                        preferences = preferences.replaceAll('recent-file "' + prefix + old + '"', 'recent-file "' + prefix + path + '"');
                    });
                    await refreshShippedText(note, path, old);
                    if (fs.stat(path).size !== new TextEncoder().encode(note.text).length ||
                        fs.readFile(path, {encoding: 'utf8'}) !== note.text) continue;
                } else if (firstInstall) {
                    fs.writeFile(path, note.text);
                } else continue; // A previously installed note may have been renamed or deleted.
                var modified = installedAt - (parseInt(note.name, 10) - 1) * 1000;
                fs.utime(path, modified, modified);
            }
            if (changed) {
                fs.writeFile(marker, JSON.stringify(renamed));
                fs.utime(marker, installedAt, installedAt);
            }
            if (!exists(config) || changed) fs.writeFile(config, preferences);
            module.onRestoreFile = function (path) {
                var slash = path.lastIndexOf('/'), folder = path.slice(0, slash);
                if (folder !== '/notes' && folder !== root + '/notes') return;
                var name = renamed[path.slice(slash + 1)];
                if (typeof name === 'string' && !exists(path) && exists(folder + '/' + name)) return folder + '/' + name;
            };
            if (session || !exists(module.arguments[module.arguments.length - 1])) module.arguments.pop();
        }
        function restore(done) {
            try {
                fs.mkdirTree(root);
                fs.mount(module.IDBFS, {}, root);
                fs.syncfs(true, async function (error) {
                    if (error) return done(error);
                    try {
                        fs.mkdirTree(root + '/notes');
                        fs.mkdirTree(root + '/settings');
                        fs.symlink(root + '/notes', '/notes');
                        fs.symlink(root + '/settings', '/settings');
                        await installNotes();
                        try { links = ((await transact('readonly', function (store) { return store.get(root); })) || []).filter(function (link) { return exists(link.path); }); }
                        catch (error) { links = []; }
                        module.storageRoot = root;
                        sync(done);
                        if (links.length) refresh();
                    } catch (failure) { done(failure); }
                });
            } catch (error) { done(error); }
        }
        function prepare() {
            fs.mkdirTree('/settings/themes');
            ['light.lua', 'dark.lua'].forEach(function (name) {
                var path = '/settings/themes/' + name;
                if (!exists(path)) fs.writeFile(path, fs.readFile('/themes/' + name));
            });
        }
        function saveAs(suggested) {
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
                    fs.mkdirTree(root + '/folders');
                    link = {path: uniquePath(root + '/folders', validName(handle.name) ? handle.name : 'Folder'), handle: handle, kind: 'directory', files: {}};
                    fs.mkdirTree(link.path + '/.tnote/trash');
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
                        fs.mkdirTree(root + '/notes');
                        link = {path: uniquePath(root + '/notes', file.name), handle: handle, kind: 'file', files: {}};
                        fs.writeFile(link.path, new Uint8Array(await file.arrayBuffer()));
                        fs.utime(link.path, file.lastModified, file.lastModified);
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
                    fs.mkdirTree(directory);
                    var paths = files.map(function (file, index) {
                        var path = uniquePath(directory, file.name);
                        fs.writeFile(path, new Uint8Array(contents[index]));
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
        async function exportFile(name, bytes) {
            try {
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
            } catch (error) { window.alert('Could not export document: ' + error.message); }
        }
        return {restore: restore, prepare: prepare, sync: sync, save: save, saveAs: saveAs, openFiles: openFiles, chooseFolder: window.showDirectoryPicker ? chooseFolder : null, conflicted: conflicted, resolve: resolve, exportFile: exportFile};
    };
})();
