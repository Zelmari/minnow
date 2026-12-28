#include "api/files.hpp"
#include "base/files.hpp"
#include "base/pack.hpp"

#include <algorithm>
#include <cerrno>
#include <dirent.h>
#include <map>
#include <memory>

namespace minnow {
namespace {

constexpr std::size_t largest_text = std::size_t{1} << 20;
constexpr std::size_t most_names = 10000;

api::FileProblem kind_of(const Error &error) {
    switch (error.code) {
    case EACCES:
    case EPERM:
    case EROFS:
        return api::FileProblem::denied;
    case ENOSPC:
    case EDQUOT:
        return api::FileProblem::full;
    case ENOTDIR:
    case EISDIR:
    case EEXIST:
    case ENOENT:
    case ELOOP:
    case ENAMETOOLONG:
        return api::FileProblem::wrong_path;
    default:
        return api::FileProblem::failed;
    }
}

std::vector<std::string> names_in(const std::string &folder) {
    std::vector<std::string> names;
    const std::unique_ptr<DIR, decltype([](DIR *dir) { closedir(dir); })> entries(
        opendir(folder.c_str()));
    while (const auto *entry = entries ? readdir(entries.get()) : nullptr) {
        if (entry->d_name[0] != '.' && names.size() < most_names) {
            names.emplace_back(entry->d_name);
        }
    }
    std::ranges::sort(names);
    return names;
}

std::string pack_text(const std::string &path) {
    const auto text = read_file(path, largest_text);
    return Packer().add(text.has_value()).add(text.value_or("")).take();
}

void unpack(const std::string &found, std::optional<std::string> &text) {
    Unpacker from(found);
    text = from.number<bool>() ? std::optional(from.text()) : std::nullopt;
}

std::string pack_names(const std::string &folder) {
    Packer names;
    for (const auto &name : names_in(folder)) {
        names.add(name);
    }
    return names.take();
}

void unpack(const std::string &found, std::vector<std::string> &names) {
    names.clear();
    for (Unpacker from(found); !from.empty();) {
        names.push_back(from.text());
    }
}

// One file or folder that a config reads. It is watched while someone does.
template <typename Value> class Watched final : public Service {
  public:
    using Load = std::string (*)(const std::string &path);
    Watched(Loop &loop, FileWatcher &watcher, const std::string &path, bool folder, Load load)
        : watcher_(watcher), path_(path), inquiry_(
                                              loop, path, [path, load] { return load(path); },
                                              [this](const std::string &found) { take(found); }),
          folder_(folder) {}

    const Value &get() {
        // It may run on for a while without readers. Files in /proc and /sys do
        // not tell when they change, so a new reader needs a new look.
        const bool look_again = running_ && !used();
        read(0);
        if (look_again) {
            look_quietly();
        }
        return value_;
    }
    bool running() const noexcept { return running_; }

  protected:
    void start() override {
        running_ = true;
        // Watch first, so that no change is missed.
        const auto look = [this] { inquiry_.look(); };
        if (auto watch = folder_ ? watcher_.folder(path_, look) : watcher_.file(path_, look)) {
            watch_ = std::move(*watch);
        }
        look_quietly();
    }
    void stop() noexcept override {
        running_ = false;
        watch_ = {};
        inquiry_.stop();
        value_ = Value();
    }

  private:
    // For a reader who is about to get the value.
    void look_quietly() {
        quiet_ = true;
        inquiry_.look();
        quiet_ = false;
    }
    void take(const std::string &found) {
        Value value;
        unpack(found, value);
        if (value != value_) {
            value_ = std::move(value);
            if (!quiet_) {
                changed(0);
            }
        }
    }

    FileWatcher &watcher_;
    std::string path_;
    Inquiry inquiry_;
    FileWatcher::Watch watch_;
    Value value_;
    bool folder_;
    bool quiet_ = false;
    bool running_ = false;
};

class FilesModule final : public api::Files {
  public:
    explicit FilesModule(Loop &loop) : loop_(loop), watcher_(loop), writer_(loop) {}

    Result<std::optional<std::string>> read(std::string_view path) override {
        return get(texts_, path, false, pack_text);
    }
    Result<std::vector<std::string>> list(std::string_view path) override {
        return get(lists_, path, true, pack_names);
    }
    Result<void> write(const api::FilesWriteOptions &options) override {
        auto path = full_path(options.path);
        if (!path) {
            return std::unexpected(path.error());
        }
        FileWriter::Done done;
        if (options.on_done) {
            done = [hear = *options.on_done](const Result<void> &result) {
                if (result) {
                    hear(std::nullopt, std::nullopt);
                } else {
                    hear(kind_of(result.error()), result.error().message);
                }
            };
        }
        writer_.write(std::move(*path), options.text, std::move(done));
        return {};
    }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    template <typename Value>
    using Sources = std::map<std::string, std::unique_ptr<Watched<Value>>, std::less<>>;

    template <typename Value>
    Result<Value> get(Sources<Value> &sources, std::string_view name, bool folder,
                      typename Watched<Value>::Load load) {
        auto path = full_path(name);
        if (!path) {
            return std::unexpected(path.error());
        }
        if (!Reactor::current()) {
            // A handler or a timer wants to know what is in there right now. If
            // it got nothing, it might write over a file that is only far away.
            return Errand::find_out(*path, [&] { return load(*path); })
                .transform([](const std::string &found) {
                    Value value;
                    unpack(found, value);
                    return value;
                });
        }
        auto found = sources.find(*path);
        if (found == sources.end()) {
            // A good moment to forget those that nobody reads any more.
            std::erase_if(sources, [](const auto &entry) { return !entry.second->running(); });
            found = sources
                        .emplace(*path, std::make_unique<Watched<Value>>(loop_, watcher_, *path,
                                                                         folder, load))
                        .first;
        }
        return found->second->get();
    }

    Loop &loop_;
    FileWatcher watcher_;
    FileWriter writer_;
    Sources<std::optional<std::string>> texts_;
    Sources<std::vector<std::string>> lists_;
};

} // namespace

std::unique_ptr<api::Files> api::Files::create(Loop &loop) {
    return std::make_unique<FilesModule>(loop);
}

} // namespace minnow
