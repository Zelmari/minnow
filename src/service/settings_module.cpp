#include "api/settings.hpp"
#include "service/log_problem.hpp"
#include "service/settings.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <yyjson.h>

namespace minnow {
namespace {

constexpr int most_depth = 32;

yyjson_mut_val *to_json(yyjson_mut_doc *document, const Data &data) {
    return std::visit(
        [&]<typename T>(const T &value) -> yyjson_mut_val * {
            if constexpr (std::same_as<T, std::monostate>) {
                return yyjson_mut_null(document);
            } else if constexpr (std::same_as<T, bool>) {
                return yyjson_mut_bool(document, value);
            } else if constexpr (std::same_as<T, std::int64_t>) {
                return yyjson_mut_sint(document, value);
            } else if constexpr (std::same_as<T, double>) {
                return yyjson_mut_real(document, value);
            } else if constexpr (std::same_as<T, std::string>) {
                return yyjson_mut_strn(document, value.data(), value.size());
            } else if constexpr (std::same_as<T, Data::List>) {
                auto *list = yyjson_mut_arr(document);
                for (const auto &entry : value) {
                    yyjson_mut_arr_append(list, to_json(document, entry));
                }
                return list;
            } else {
                auto *table = yyjson_mut_obj(document);
                for (const auto &[name, entry] : value) {
                    yyjson_mut_obj_add(table, yyjson_mut_strn(document, name.data(), name.size()),
                                       to_json(document, entry));
                }
                return table;
            }
        },
        data.value);
}

Data from_json(yyjson_val *value, int depth) {
    if (yyjson_is_bool(value)) {
        return {yyjson_get_bool(value)};
    }
    if (yyjson_is_real(value) || (yyjson_is_uint(value) && yyjson_get_uint(value) > INT64_MAX)) {
        return {yyjson_get_num(value)};
    }
    if (yyjson_is_int(value)) {
        return {yyjson_get_sint(value)};
    }
    if (yyjson_is_str(value)) {
        return {std::string(yyjson_get_str(value), yyjson_get_len(value))};
    }
    std::size_t index = 0, count = 0;
    yyjson_val *entry = nullptr, *key = nullptr;
    if (yyjson_is_arr(value) && depth < most_depth) {
        Data::List list;
        yyjson_arr_foreach(value, index, count, entry) {
            list.push_back(from_json(entry, depth + 1));
        }
        return {std::move(list)};
    }
    if (yyjson_is_obj(value) && depth < most_depth) {
        Data::Table table;
        yyjson_obj_foreach(value, index, count, key, entry) {
            table.emplace_back(std::string(yyjson_get_str(key), yyjson_get_len(key)),
                               from_json(entry, depth + 1));
        }
        return {std::move(table)};
    }
    return {};
}

std::string settings_path() {
    const char *state = std::getenv("XDG_STATE_HOME");
    const std::string folder =
        state && *state ? state : full_path("~/.local/state").value_or("/nonexistent");
    return folder + "/minnow/settings.json";
}

class SettingsModule final : public api::Settings {
  public:
    explicit SettingsModule(Loop &loop)
        : watcher_(loop), writer_(loop), settings_(loop, writer_, watcher_, settings_path()) {
        settings_.on_problem = log_problem;
    }

    std::vector<std::string> names() override {
        auto names = settings_.names();
        std::ranges::sort(names);
        return names;
    }
    std::optional<Data> get(std::string_view name, const std::optional<Data> &fallback) override {
        const auto text = settings_.get(name);
        if (!text) {
            return fallback;
        }
        const std::unique_ptr<yyjson_doc, decltype([](yyjson_doc *doc) { yyjson_doc_free(doc); })>
            document(yyjson_read(text->data(), text->size(), 0));
        return from_json(yyjson_doc_get_root(document.get()), 0);
    }
    Result<void> set(std::string_view name, const Data &value) override {
        const std::unique_ptr<yyjson_mut_doc,
                              decltype([](yyjson_mut_doc *doc) { yyjson_mut_doc_free(doc); })>
            document(yyjson_mut_doc_new(nullptr));
        const auto *root = to_json(document.get(), value);
        std::size_t size = 0;
        const std::unique_ptr<char, decltype([](char *data) { std::free(data); })> text(
            yyjson_mut_val_write(root, 0, &size));
        if (!text) {
            return failure("Only valid text can be saved");
        }
        return settings_.set(name, {text.get(), size});
    }
    void remove(std::string_view name) override { settings_.remove(name); }

  protected:
    void start() override {}
    void stop() noexcept override {}

  private:
    FileWatcher watcher_;
    FileWriter writer_;
    minnow::Settings settings_;
};

} // namespace

std::unique_ptr<api::Settings> api::Settings::create(Loop &loop) {
    return std::make_unique<SettingsModule>(loop);
}

} // namespace minnow
