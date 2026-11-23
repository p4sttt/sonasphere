#pragma once
#include <json-c/json.h>
#include <memory>
#include <stdexcept>
#include <string>

namespace sona::lsp
{
// each value owns one reference, including values borrowed from a container.
class Json {
    std::shared_ptr<json_object> value_;
    explicit Json (json_object* value) : value_ (value, json_object_put) {}

public:
    Json () = default;
    Json (int64_t n) : Json (json_object_new_int64 (n)) {}
    Json (int n) : Json (static_cast<int64_t> (n)) {}
    Json (bool b) : Json (json_object_new_boolean (b)) {}
    Json (const char* s) : Json (json_object_new_string (s)) {}
    Json (const std::string& s) :
        Json (json_object_new_string_len (s.data(), static_cast<int> (s.size()))) {}
    Json (std::initializer_list<std::pair<std::string, Json>> fields) :
        Json (json_object_new_object()) {
        for (const auto& [key, value] : fields)
            put (key, value);
    }
    static Json
    array () {
        return Json (json_object_new_array());
    }
    static Json
    parse (const std::string& input) {
        std::unique_ptr<json_tokener, decltype (&json_tokener_free)> tok (
            json_tokener_new(),
            json_tokener_free
        );
        json_tokener_set_flags (tok.get(), JSON_TOKENER_STRICT | JSON_TOKENER_VALIDATE_UTF8);
        Json result (
            json_tokener_parse_ex (tok.get(), input.c_str(), static_cast<int> (input.size() + 1))
        );
        if (json_tokener_get_error (tok.get()) != json_tokener_success)
            throw std::invalid_argument ("invalid json");
        return result;
    }
    std::string
    dump () const {
        return json_object_to_json_string_ext (value_.get(), JSON_C_TO_STRING_PLAIN);
    }
    void
    put (const std::string& key, const Json& v) {
        json_object_object_add (value_.get(), key.c_str(), json_object_get (v.value_.get()));
    }
    void
    append (const Json& v) {
        json_object_array_add (value_.get(), json_object_get (v.value_.get()));
    }
    bool
    is (json_type type) const {
        return json_object_is_type (value_.get(), type);
    }
    bool
    has (const char* key) const {
        return json_object_object_get_ex (value_.get(), key, nullptr);
    }
    Json
    operator[] (const char* key) const {
        return Json (json_object_get (json_object_object_get (value_.get(), key)));
    }
    Json
    item (size_t index) const {
        if (!is (json_type_array) || index >= count())
            throw std::invalid_argument ("expected array item");
        return Json (json_object_get (json_object_array_get_idx (value_.get(), index)));
    }
    size_t
    count () const {
        if (!is (json_type_array))
            throw std::invalid_argument ("expected array");
        return json_object_array_length (value_.get());
    }
    int64_t
    number () const {
        if (!is (json_type_int))
            throw std::invalid_argument ("expected integer");
        return json_object_get_int64 (value_.get());
    }
    std::string
    string () const {
        if (!is (json_type_string))
            throw std::invalid_argument ("expected string");
        return { json_object_get_string (value_.get()),
                 static_cast<size_t> (json_object_get_string_len (value_.get())) };
    }
};
}  // namespace sona::lsp
