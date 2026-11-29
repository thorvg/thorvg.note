#include <algorithm>
#include <ctime>
#include <random>
#include "internal.h"

namespace storage::detail
{
thread_local const Hooks* hooks = nullptr;

namespace
{
Error inject(Stage stage)
{
    if (hooks && hooks->before)
        if (auto error = hooks->before(stage)) return failure(ErrorCode::Io, "injected I/O failure", error);
    return {};
}

Error conflict(const char* message, std::error_code system = {})
{
    return failure(ErrorCode::Conflict, message, system);
}

Result<Path> mutationTarget(const Path& path, const DiskStamp& expected)
{
    if (!expected.exists()) return {{}, failure(ErrorCode::NotFound, "a saved file is required")};
    if (path.empty() || path.native().find(Path::value_type(0)) != Path::string_type::npos)
        return {{}, failure(ErrorCode::InvalidPath, "invalid source path")};
    std::error_code ec;
    auto status = std::filesystem::symlink_status(path, ec);
    if (ec == std::errc::no_such_file_or_directory) return {{}, conflict("original file disappeared", ec)};
    if (ec) return {{}, failure(ErrorCode::Io, "cannot inspect source file", ec)};
    if (!std::filesystem::is_regular_file(status)) return {{}, failure(ErrorCode::InvalidPath, "source must name a regular file")};
    auto source = resolve(path, false);
    if (!source) return source;
    if (source.value != Access::get(expected)->target)
        return {{}, conflict("source path differs from the supplied baseline")};
    if (auto error = check(source.value, expected, nullptr)) return {{}, error};
    return source;
}

// Stages and installs the output; stamp describes the installed bytes once staging is committed.
Error stage(const Path& path, std::string_view text, const SaveOptions& options, Control* control, StagingFile& staging, DiskStamp& stamp)
{
    if (auto error = cancelled(control)) return error;
    if (auto error = validateOutput(text, options.format, options.maxBytes)) return error;
    auto target = resolve(path, true);
    if (!target) return target.error;
    auto existing = options.expected.exists();
    NativeFile original;
    FileInfo originalInfo;
    if (existing) {
        auto input = openFile(target.value);
        if (!input) return input.error.code == ErrorCode::NotFound ? conflict("original file disappeared", input.error.system) : input.error;
        original = std::move(input.value);
        auto info = fileInfo(original);
        if (!info) return info.error;
        if (!Access::get(options.expected)->info.sameFile(info.value)) return conflict("file differs from the supplied baseline");
        if (auto error = writable(target.value, info.value)) return error;
        originalInfo = info.value;
    }
    if (auto error = inject(Stage::Create)) return error;
    if (auto error = createStaging(staging, target.value, existing)) return error;
    Sha256 hash;
    auto error = encodeChunks(text, options.format, [&](std::string_view bytes) {
        while (!bytes.empty()) {
            if (auto error = cancelled(control)) return error;
            if (auto error = inject(Stage::Write)) return error;
            auto written = writeBytes(staging.file, bytes.substr(0, hooks ? hooks->maxWrite : bytes.size()));
            if (!written) return written.error;
            if (!written.value) return failure(ErrorCode::Io, "zero length write");
            hash.append(bytes.substr(0, written.value));
            bytes.remove_prefix(written.value);
        }
        return Error{};
    });
    if (error) return error;
    if (auto error = inject(Stage::Metadata)) return error;
    if (existing)
        if (auto error = copyMetadata(original, staging.file, originalInfo)) return error;
    if (auto error = inject(Stage::FileSync)) return error;
    if (auto error = syncFile(staging.file)) return error;
    // Replacement keeps the staged file's identity, so it serves as the next baseline.
    auto staged = fileInfo(staging.file);
    if (!staged) return staged.error;
    if (auto error = inject(Stage::Close)) return error;
    if (auto error = staging.file.close()) return error;
    if (auto error = inject(Stage::Verify)) return error;
    if (auto error = check(path, options.expected, control)) return error;
    if (existing) {
        auto info = fileInfo(original);
        if (!info) return info.error;
        if (!(info.value == originalInfo)) return conflict("file metadata changed while saving");
    }
    // A symlink or parent path may have been redirected while staging was written.
    auto commitTarget = resolve(path, true);
    if (!commitTarget || commitTarget.value != target.value) return conflict("save target changed");
    // Prepared before replacement so that no later failure can lose the new baseline.
    stamp = Access::stamp({target.value, staged.value, hash.finish(), true});
    if (auto error = inject(Stage::Commit)) return error;
    if (control && !control->commit()) return cancelled(control);
    error = commit(staging, target.value, existing);
    if (!error) error = inject(Stage::DirectorySync);
    if (!error) error = syncDirectory(staging);
    return error;
}
}  // namespace

std::string randomId()
{
    std::random_device random;
    constexpr char hex[] = "0123456789abcdef";
    std::string result;
    for (unsigned i = 0; i < 4; ++i) {
        auto value = random();
        for (unsigned shift = 0; shift < 32; shift += 4)
            result += hex[(value >> shift) & 15];
    }
    return result;
}

Result<Path> resolve(const Path& path, bool allowMissing)
{
    if (path.empty() || path.native().find(Path::value_type(0)) != Path::string_type::npos)
        return {{}, failure(ErrorCode::InvalidPath, "empty path or embedded NUL")};
    std::error_code ec;
    auto absolute = std::filesystem::absolute(path, ec);
    if (ec) return {{}, failure(ErrorCode::InvalidPath, "cannot make path absolute", ec)};
    auto target = std::filesystem::canonical(absolute, ec);
    if (!ec) return {std::move(target), {}};
    if (ec != std::errc::no_such_file_or_directory || !allowMissing)
        return {{}, failure(ec == std::errc::no_such_file_or_directory ? ErrorCode::NotFound : ErrorCode::Io, "cannot resolve file", ec)};
    // A dangling symlink is not a request to replace the link with a new file.
    std::error_code linkError;
    if (std::filesystem::is_symlink(std::filesystem::symlink_status(absolute, linkError)))
        return {{}, failure(ErrorCode::NotFound, "dangling symbolic link")};
    auto parent = std::filesystem::canonical(absolute.parent_path(), ec);
    if (ec) return {{}, failure(ErrorCode::NotFound, "parent directory is unavailable", ec)};
    return {parent / absolute.filename(), {}};
}

DiskStamp Access::stamp(StampData data)
{
    DiskStamp result;
    result.data = std::make_shared<const StampData>(std::move(data));
    return result;
}

Error readAll(const NativeFile& input, const FileInfo& info, std::optional<size_t> limit, const Control* control, const Sink& sink)
{
    if (limit && info.size > *limit) return failure(ErrorCode::TooLarge, "file exceeds limit");
    std::array<char, 64 * 1024> buffer;
    uint64_t total = 0;
    for (;;) {
        if (auto error = cancelled(control)) return error;
        auto count = readBytes(input, buffer.data(), buffer.size());
        if (!count) return count.error;
        if (!count.value) break;
        if (count.value > info.size - total) return conflict("file grew while reading");
        total += count.value;
        if (auto error = sink({buffer.data(), count.value})) return error;
    }
    auto after = fileInfo(input);
    if (!after) return after.error;
    if (!(info == after.value) || total != info.size) return conflict("file changed while reading");
    return {};
}

Result<LoadedFile> load(const Path& path, LoadOptions options, const Control* control)
{
    return guarded<Result<LoadedFile>>([&]() -> Result<LoadedFile> {
        if (auto error = cancelled(control)) return {{}, error};
        auto target = resolve(path, options.createIfMissing);
        if (!target) return {{}, target.error};
        std::error_code ec;
        LoadedFile loaded;
        loaded.path = std::filesystem::absolute(path, ec);
        if (ec) return {{}, failure(ErrorCode::InvalidPath, "cannot make path absolute", ec)};
        auto input = openFile(target.value);
        if (!input) {
            if (input.error.code != ErrorCode::NotFound || !options.createIfMissing) return {{}, input.error};
            loaded.stamp = Access::stamp({target.value, {}, {}, false});
            return {std::move(loaded), {}};
        }
        auto info = fileInfo(input.value);
        if (!info) return {{}, info.error};
        Sha256 hash;
        Decoder decoder(options.maxBytes);
        auto error = readAll(input.value, info.value, options.maxBytes, control, [&](std::string_view bytes) {
            hash.append(bytes);
            return decoder.append(bytes);
        });
        if (!error) error = input.value.close();
        if (error) return {{}, error};
        auto text = decoder.finish();
        if (!text) return {{}, text.error};
        static_cast<Text&>(loaded) = std::move(text.value);
        loaded.stamp = Access::stamp({target.value, info.value, hash.finish(), true});
        return {std::move(loaded), {}};
    });
}

Error check(const Path& path, const DiskStamp& expected, const Control* control)
{
    auto baseline = Access::get(expected);
    auto target = resolve(path, true);
    if (!target) return expected.exists() && target.error.code == ErrorCode::NotFound ? conflict("original file disappeared", target.error.system) : target.error;
    auto input = openFile(target.value);
    if (!input) {
        if (input.error.code != ErrorCode::NotFound) return input.error;
        if (expected.exists()) return conflict("original file disappeared", input.error.system);
        return baseline && baseline->target != target.value ? conflict("baseline belongs to another destination") : Error{};
    }
    if (!expected.exists()) return conflict("destination already exists");
    auto info = fileInfo(input.value);
    if (!info) return info.error;
    // OS services may update metadata after a save without changing the file's bytes.
    if (!baseline->info.sameFile(info.value) || baseline->info.size != info.value.size) return conflict("file differs from the supplied baseline");
    Sha256 hash;
    auto error = readAll(input.value, info.value, {}, control, [&](std::string_view bytes) {
        hash.append(bytes);
        return Error{};
    });
    if (error) return error;
    return hash.finish() == baseline->digest ? Error{} : conflict("file differs from the supplied baseline");
}

SaveResult save(const Path& path, std::string_view text, SaveOptions options, Control* control)
{
    SaveResult result;
    StagingFile staging;
    DiskStamp stamp;
    result.error = guarded<Error>([&] { return stage(path, text, options, control, staging, stamp); });
    if (!staging.committed) return result;
    result.state = result.error ? SaveState::CommittedDurabilityUnknown : SaveState::Committed;
    result.stamp = std::move(stamp);
    return result;
}
}  // namespace storage::detail

namespace storage
{
bool DiskStamp::exists() const
{
    return data && data->exists;
}

std::array<uint8_t, 32> DiskStamp::digest() const
{
    return data ? data->digest : std::array<uint8_t, 32>{};
}

Result<LoadedFile> load(const Path& path, LoadOptions options)
{
    return detail::load(path, options, nullptr);
}

SaveResult save(const Path& path, std::string_view text, SaveOptions options)
{
    return detail::save(path, text, std::move(options), nullptr);
}

Result<DiskStamp> rename(const Path& path, const Path& filename, const DiskStamp& expected)
{
    return detail::guarded<Result<DiskStamp>>([&]() -> Result<DiskStamp> {
        const auto& name = filename.native();
        if (name.empty() || filename != filename.filename() || filename == "." || filename == ".."
            || std::any_of(name.begin(), name.end(), [](unsigned char ch) { return ch < 32 || ch == 127 || ch == '\\'; }))
            return {{}, detail::failure(ErrorCode::InvalidPath, "enter a filename without path separators or control characters")};
        auto source = detail::mutationTarget(path, expected);
        if (!source) return {{}, source.error};
        auto baseline = *detail::Access::get(expected);
        baseline.target = source.value.parent_path() / filename;
        auto stamp = detail::Access::stamp(std::move(baseline));
        if (auto error = detail::changeName(source.value, detail::Access::get(stamp)->target, detail::Access::get(expected)->info)) return {{}, error};
        return {std::move(stamp), {}};
    });
}

Result<DiskStamp> move(const Path& path, const Path& directory, const DiskStamp& expected)
{
    return detail::guarded<Result<DiskStamp>>([&]() -> Result<DiskStamp> {
        auto source = detail::mutationTarget(path, expected);
        if (!source) return {{}, source.error};
        auto destination = detail::resolve(directory, false);
        if (!destination) return {{}, destination.error};
        std::error_code ec;
        if (!std::filesystem::is_directory(destination.value, ec)) return {{}, detail::failure(ErrorCode::InvalidPath, "destination must name a directory", ec)};
        auto baseline = *detail::Access::get(expected);
        baseline.target = destination.value / source.value.filename();
        auto stamp = detail::Access::stamp(std::move(baseline));
        if (auto error = detail::changeName(source.value, detail::Access::get(stamp)->target, detail::Access::get(expected)->info)) return {{}, error};
        return {std::move(stamp), {}};
    });
}

Error remove(const Path& path, const DiskStamp& expected)
{
    return detail::guarded<Error>([&] {
        auto source = detail::mutationTarget(path, expected);
        if (!source) return source.error;
        return detail::changeName(source.value, {}, detail::Access::get(expected)->info);
    });
}

Result<Path> trash(const Path& path, const DiskStamp& expected)
{
    return detail::guarded<Result<Path>>([&]() -> Result<Path> {
        auto source = detail::mutationTarget(path, expected);
        if (!source) return source;
#if defined(__APPLE__) || (defined(__linux__) && !defined(__EMSCRIPTEN__))
        return detail::moveToTrash(source.value, detail::Access::get(expected)->info);
#else
        Path folder;
        std::error_code ec;
        for (auto parent = source.value.parent_path(); folder.empty() && !parent.empty(); parent = parent.parent_path()) {
            if (std::filesystem::is_directory(parent / ".tnote/trash", ec)) folder = parent / ".tnote/trash";
            if (parent == parent.root_path()) break;
        }
        if (folder.empty()) {
            folder = source.value.parent_path() / ".tnote/trash";
            if (!std::filesystem::create_directories(folder, ec) && ec) return {{}, detail::failure(ErrorCode::Io, "cannot create the trash folder", ec)};
        }
        auto target = folder / source.value.filename();
        if (std::filesystem::exists(std::filesystem::symlink_status(target, ec))) {
            auto now = std::time(nullptr);
            std::tm local{};
#if defined(_WIN32)
            localtime_s(&local, &now);
#else
            localtime_r(&now, &local);
#endif
            char stamp[32];
            std::strftime(stamp, sizeof(stamp), " %Y-%m-%d %H-%M-%S", &local);
            auto name = source.value.stem();
            name += stamp;
            name += source.value.extension();
            target = folder / name;
        }
        if (auto error = detail::changeName(source.value, target, detail::Access::get(expected)->info)) return {{}, error};
        return {target, {}};
#endif
    });
}

bool trashAvailable()
{
#if defined(__APPLE__) || (defined(__linux__) && !defined(__EMSCRIPTEN__))
    return true;
#else
    return false;
#endif
}
}  // namespace storage
