#include "p3fes/json/json_writer.hpp"

#include <stdexcept>

namespace p3fes::json {

std::string JsonWriter::escape(std::string_view s)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string r;
    r.reserve(s.size() + 2);
    for (const char ch : s) {
        const auto c = static_cast<unsigned char>(ch);
        switch (c) {
        case '"': r += "\\\""; break;
        case '\\': r += "\\\\"; break;
        case '\n': r += "\\n"; break;
        case '\r': r += "\\r"; break;
        case '\t': r += "\\t"; break;
        default:
            if (c < 0x20 || c >= 0x7F) {
                // Non-ASCII bytes are escaped as Latin-1 code points so the
                // output is always valid JSON, whatever the input encoding.
                r += "\\u00";
                r.push_back(kHex[c >> 4]);
                r.push_back(kHex[c & 0x0F]);
            } else {
                r.push_back(static_cast<char>(c));
            }
        }
    }
    return r;
}

void JsonWriter::newline()
{
    out_ << '\n';
    for (std::size_t i = 0; i < stack_.size(); ++i) {
        out_ << "  ";
    }
}

void JsonWriter::beforeValue()
{
    if (afterKey_) {
        afterKey_ = false;
        return;
    }
    if (stack_.empty()) {
        if (rootWritten_) {
            throw std::logic_error("JSON: more than one root value");
        }
        rootWritten_ = true;
        return;
    }
    Frame& top = stack_.back();
    if (top.isObject) {
        throw std::logic_error("JSON: value in object without key");
    }
    if (!top.empty) {
        out_ << ',';
    }
    top.empty = false;
    newline();
}

JsonWriter& JsonWriter::key(std::string_view name)
{
    if (stack_.empty() || !stack_.back().isObject || afterKey_) {
        throw std::logic_error("JSON: key outside object");
    }
    Frame& top = stack_.back();
    if (!top.empty) {
        out_ << ',';
    }
    top.empty = false;
    newline();
    out_ << '"' << escape(name) << "\": ";
    afterKey_ = true;
    return *this;
}

JsonWriter& JsonWriter::beginObject()
{
    beforeValue();
    out_ << '{';
    stack_.push_back({true, true});
    return *this;
}

JsonWriter& JsonWriter::endObject()
{
    if (stack_.empty() || !stack_.back().isObject || afterKey_) {
        throw std::logic_error("JSON: unbalanced endObject");
    }
    const bool empty = stack_.back().empty;
    stack_.pop_back();
    if (!empty) {
        newline();
    }
    out_ << '}';
    return *this;
}

JsonWriter& JsonWriter::beginArray()
{
    beforeValue();
    out_ << '[';
    stack_.push_back({false, true});
    return *this;
}

JsonWriter& JsonWriter::endArray()
{
    if (stack_.empty() || stack_.back().isObject) {
        throw std::logic_error("JSON: unbalanced endArray");
    }
    const bool empty = stack_.back().empty;
    stack_.pop_back();
    if (!empty) {
        newline();
    }
    out_ << ']';
    return *this;
}

JsonWriter& JsonWriter::value(std::string_view s)
{
    beforeValue();
    out_ << '"' << escape(s) << '"';
    return *this;
}

JsonWriter& JsonWriter::value(std::uint64_t v)
{
    beforeValue();
    out_ << v;
    return *this;
}

JsonWriter& JsonWriter::value(std::int64_t v)
{
    beforeValue();
    out_ << v;
    return *this;
}

JsonWriter& JsonWriter::value(bool v)
{
    beforeValue();
    out_ << (v ? "true" : "false");
    return *this;
}

JsonWriter& JsonWriter::null()
{
    beforeValue();
    out_ << "null";
    return *this;
}

void JsonWriter::finish()
{
    if (!stack_.empty() || afterKey_) {
        throw std::logic_error("JSON: unclosed containers");
    }
    out_ << '\n';
}

} // namespace p3fes::json
