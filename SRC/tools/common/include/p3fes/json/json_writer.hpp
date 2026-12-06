// Minimal streaming JSON writer for manifests. Output is deterministic
// (key order is the order of calls) so manifests can be diffed between runs.
#pragma once

#include <cstdint>
#include <ostream>
#include <string>
#include <string_view>
#include <vector>

namespace p3fes::json {

class JsonWriter {
public:
    explicit JsonWriter(std::ostream& out) : out_(out) {}

    JsonWriter& beginObject();
    JsonWriter& endObject();
    JsonWriter& beginArray();
    JsonWriter& endArray();
    JsonWriter& key(std::string_view name);

    JsonWriter& value(std::string_view s);
    JsonWriter& value(const char* s) { return value(std::string_view(s)); }
    JsonWriter& value(std::uint64_t v);
    JsonWriter& value(std::int64_t v);
    JsonWriter& value(std::uint32_t v) { return value(static_cast<std::uint64_t>(v)); }
    JsonWriter& value(int v) { return value(static_cast<std::int64_t>(v)); }
    JsonWriter& value(bool v);
    JsonWriter& null();

    // Throws std::logic_error if containers are still open.
    void finish();

    [[nodiscard]] static std::string escape(std::string_view s);

private:
    struct Frame {
        bool isObject;
        bool empty;
    };
    void beforeValue();
    void newline();

    std::ostream& out_;
    std::vector<Frame> stack_;
    bool afterKey_ = false;
    bool rootWritten_ = false;
};

} // namespace p3fes::json
