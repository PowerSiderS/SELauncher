/*
 * Json.h
 *
 * A small, dependency-free JSON value: exactly what the launcher needs to
 * read and write its configuration and update catalogue. Supports null, bool,
 * number, string, array and object. Object key order is preserved so files
 * stay diff-friendly.
 */
#pragma once

#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace se {

class Json {
public:
	enum class Type { Null, Bool, Number, String, Array, Object };

	Json() = default;
	Json(std::nullptr_t) {}
	Json(bool value) : type_(Type::Bool), bool_(value) {}
	Json(double value) : type_(Type::Number), number_(value) {}
	Json(int value) : type_(Type::Number), number_(static_cast<double>(value)) {}
	Json(const char* value) : type_(Type::String), string_(value ? value : "") {}
	Json(std::string value) : type_(Type::String), string_(std::move(value)) {}

	static Json MakeArray();
	static Json MakeObject();

	Type GetType() const { return type_; }
	bool IsNull() const { return type_ == Type::Null; }
	bool IsBool() const { return type_ == Type::Bool; }
	bool IsNumber() const { return type_ == Type::Number; }
	bool IsString() const { return type_ == Type::String; }
	bool IsArray() const { return type_ == Type::Array; }
	bool IsObject() const { return type_ == Type::Object; }

	bool AsBool(bool fallback = false) const;
	double AsNumber(double fallback = 0.0) const;
	int AsInt(int fallback = 0) const;
	std::string AsString(const std::string& fallback = std::string()) const;

	// Number of array elements or object members; 0 for scalars.
	std::size_t Size() const;

	// Read-only access. Missing keys and out-of-range indices return a shared
	// null value, so chained lookups are always safe.
	const Json& operator[](std::size_t index) const;
	const Json& operator[](const std::string& key) const;

	// Mutation. Object writes insert or replace; array writes grow the array.
	Json& operator[](const std::string& key);
	Json& operator[](std::size_t index);
	void Push(Json value);

	bool Has(const std::string& key) const;

	// Parses `text`; on success writes `out` and returns true. On any syntax
	// error returns false and leaves `out` untouched.
	static bool Parse(const std::string& text, Json& out);

	// Serialises the value. `indent` is the number of spaces per nesting level
	// (0 produces a compact single-line document).
	std::string Dump(int indent = 0) const;

private:
	void DumpInto(std::string& out, int indent, int depth) const;

	Type type_ = Type::Null;
	bool bool_ = false;
	double number_ = 0.0;
	std::string string_;
	std::vector<Json> array_;
	std::vector<std::pair<std::string, Json>> object_;
};

} // namespace se
