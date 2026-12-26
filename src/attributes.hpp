#pragma once
// Attribute values of vector features, read leniently (internal header).
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>
#include <unordered_map>
#include <variant>

#include "ogccdb/cdb13/vector.hpp"

namespace ogccdb::runtime {

inline std::optional<double> as_number(const cdb13::FieldValue& v) {
    if (const auto* i = std::get_if<std::int64_t>(&v)) return double(*i);
    if (const auto* d = std::get_if<double>(&v)) return *d;
    if (const auto* s = std::get_if<std::string>(&v)) {
        char* end = nullptr;
        const double d = std::strtod(s->c_str(), &end);
        if (end != s->c_str()) return d;
    }
    return std::nullopt;
}
inline std::string as_text(const cdb13::FieldValue& v) {
    if (const auto* s = std::get_if<std::string>(&v)) {
        std::string t = *s;
        while (!t.empty() && (t.back() == ' ' || t.back() == '\0')) t.pop_back();
        return t;
    }
    return {};
}
inline bool as_bool(const cdb13::FieldValue& v) {
    if (const auto* b = std::get_if<bool>(&v)) return *b;
    if (const auto* i = std::get_if<std::int64_t>(&v)) return *i != 0;
    if (const auto* s = std::get_if<std::string>(&v)) return !s->empty() && (*s)[0] != 'F' && (*s)[0] != 'f' && (*s)[0] != '0' && (*s)[0] != 'N' && (*s)[0] != 'n' && (*s)[0] != ' ';
    return false;
}

/// Looks up attributes of the features of one tile: the instance-level column
/// if the tile has it, else the class-level value of the feature's class
/// (CDB 1.3 Vol 1 §10.7.1.2). The class rows are indexed once.
class Attributes {
public:
    explicit Attributes(const cdb13::VectorTile& t) : t_(t) {
        for (std::size_t i = 0; i < t.fields.size(); ++i) instance_[t.fields[i].name] = i;
        for (std::size_t i = 0; i < t.class_fields.size(); ++i) class_[t.class_fields[i].name] = i;
        const auto cnam = instance_.find("CNAM");
        cnam_column_ = cnam == instance_.end() ? -1 : int(cnam->second);
        const auto key = class_.find("CNAM");
        if (key != class_.end())
            for (std::size_t r = 0; r < t.classes.size(); ++r) rows_.emplace(as_text(t.classes[r][key->second]), r);
    }
    bool has(const char* name) const { return instance_.count(name) || class_.count(name); }
    const cdb13::FieldValue* get(std::size_t feature, const char* name) const {
        const auto i = instance_.find(name);
        if (i != instance_.end()) {
            const cdb13::FieldValue& v = t_.features[feature].values[i->second];
            if (!std::holds_alternative<std::monostate>(v) && !(std::holds_alternative<std::string>(v) && as_text(v).empty()))
                return &v;
        }
        const auto c = class_.find(name);
        if (c == class_.end() || cnam_column_ < 0) return nullptr;
        const auto row = rows_.find(as_text(t_.features[feature].values[std::size_t(cnam_column_)]));
        if (row == rows_.end()) return nullptr;
        const cdb13::FieldValue& v = t_.classes[row->second][c->second];
        return std::holds_alternative<std::monostate>(v) ? nullptr : &v;
    }
    std::optional<double> number(std::size_t f, const char* name) const {
        const auto* v = get(f, name);
        return v ? as_number(*v) : std::nullopt;
    }
    std::string text(std::size_t f, const char* name) const {
        const auto* v = get(f, name);
        return v ? as_text(*v) : std::string();
    }

private:
    const cdb13::VectorTile& t_;
    std::unordered_map<std::string, std::size_t> instance_, class_, rows_;
    int cnam_column_ = -1;
};

}  // namespace ogccdb::runtime
