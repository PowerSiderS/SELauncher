/*
 * Json.cpp
 *
 * Recursive-descent parser and serialiser for the small Json value type.
 * Deliberately strict: trailing content, bad escapes and malformed numbers
 * are all reported as parse failures rather than silently ignored.
 */
#include "Json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace se {

namespace {

const Json& NullValue()
{
	static const Json null_value;
	return null_value;
}

void AppendEscaped(std::string& out, const std::string& text)
{
	out.push_back('"');
	for (const char ch : text)
	{
		switch (ch)
		{
		case '"': out += "\\\""; break;
		case '\\': out += "\\\\"; break;
		case '\b': out += "\\b"; break;
		case '\f': out += "\\f"; break;
		case '\n': out += "\\n"; break;
		case '\r': out += "\\r"; break;
		case '\t': out += "\\t"; break;
		default:
			if (static_cast<unsigned char>(ch) < 0x20)
			{
				char buffer[8];
				std::snprintf(buffer, sizeof(buffer), "\\u%04x", static_cast<unsigned char>(ch));
				out += buffer;
			}
			else
			{
				out.push_back(ch);
			}
			break;
		}
	}
	out.push_back('"');
}

std::string NumberToString(double value)
{
	if (std::isfinite(value) && value == static_cast<double>(static_cast<long long>(value)))
	{
		char buffer[32];
		std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(value));
		return buffer;
	}
	char buffer[40];
	std::snprintf(buffer, sizeof(buffer), "%.17g", value);
	return buffer;
}

class Parser {
public:
	explicit Parser(const std::string& text)
		: cursor_(text.data()), end_(text.data() + text.size())
	{
	}

	bool Parse(Json& out)
	{
		// Tolerate a UTF-8 BOM: Notepad and many editors add one, and a config
		// saved that way should not be silently ignored.
		if (end_ - cursor_ >= 3 && static_cast<unsigned char>(cursor_[0]) == 0xEF &&
			static_cast<unsigned char>(cursor_[1]) == 0xBB && static_cast<unsigned char>(cursor_[2]) == 0xBF)
		{
			cursor_ += 3;
		}

		SkipWhitespace();
		if (!ParseValue(out))
			return false;
		SkipWhitespace();
		return cursor_ == end_;
	}

private:
	void SkipWhitespace()
	{
		while (cursor_ < end_)
		{
			const char c = *cursor_;
			if (c == ' ' || c == '\t' || c == '\n' || c == '\r')
				++cursor_;
			else
				break;
		}
	}

	bool ParseValue(Json& out)
	{
		SkipWhitespace();
		if (cursor_ >= end_)
			return false;

		switch (*cursor_)
		{
		case '{': return ParseObject(out);
		case '[': return ParseArray(out);
		case '"':
		{
			std::string text;
			if (!ParseString(text))
				return false;
			out = Json(std::move(text));
			return true;
		}
		case 't': return ParseKeyword("true", Json(true), out);
		case 'f': return ParseKeyword("false", Json(false), out);
		case 'n': return ParseKeyword("null", Json(nullptr), out);
		default: return ParseNumber(out);
		}
	}

	bool ParseKeyword(const char* keyword, Json value, Json& out)
	{
		const std::size_t length = std::strlen(keyword);
		if (static_cast<std::size_t>(end_ - cursor_) < length || std::strncmp(cursor_, keyword, length) != 0)
			return false;
		cursor_ += length;
		out = std::move(value);
		return true;
	}

	bool ParseObject(Json& out)
	{
		++cursor_; // '{'
		out = Json::MakeObject();
		SkipWhitespace();
		if (cursor_ < end_ && *cursor_ == '}')
		{
			++cursor_;
			return true;
		}

		while (true)
		{
			SkipWhitespace();
			std::string key;
			if (!ParseString(key))
				return false;
			SkipWhitespace();
			if (cursor_ >= end_ || *cursor_ != ':')
				return false;
			++cursor_;

			Json value;
			if (!ParseValue(value))
				return false;
			out[key] = std::move(value);

			SkipWhitespace();
			if (cursor_ >= end_)
				return false;
			if (*cursor_ == ',')
			{
				++cursor_;
				continue;
			}
			if (*cursor_ == '}')
			{
				++cursor_;
				return true;
			}
			return false;
		}
	}

	bool ParseArray(Json& out)
	{
		++cursor_; // '['
		out = Json::MakeArray();
		SkipWhitespace();
		if (cursor_ < end_ && *cursor_ == ']')
		{
			++cursor_;
			return true;
		}

		while (true)
		{
			Json value;
			if (!ParseValue(value))
				return false;
			out.Push(std::move(value));

			SkipWhitespace();
			if (cursor_ >= end_)
				return false;
			if (*cursor_ == ',')
			{
				++cursor_;
				continue;
			}
			if (*cursor_ == ']')
			{
				++cursor_;
				return true;
			}
			return false;
		}
	}

	bool ParseString(std::string& out)
	{
		if (cursor_ >= end_ || *cursor_ != '"')
			return false;
		++cursor_;
		out.clear();

		while (cursor_ < end_)
		{
			const char c = *cursor_++;
			if (c == '"')
				return true;
			if (c != '\\')
			{
				out.push_back(c);
				continue;
			}

			if (cursor_ >= end_)
				return false;
			const char escape = *cursor_++;
			switch (escape)
			{
			case '"': out.push_back('"'); break;
			case '\\': out.push_back('\\'); break;
			case '/': out.push_back('/'); break;
			case 'b': out.push_back('\b'); break;
			case 'f': out.push_back('\f'); break;
			case 'n': out.push_back('\n'); break;
			case 'r': out.push_back('\r'); break;
			case 't': out.push_back('\t'); break;
			case 'u':
			{
				if (end_ - cursor_ < 4)
					return false;
				unsigned int code = 0;
				for (int i = 0; i < 4; ++i)
				{
					const char h = *cursor_++;
					code <<= 4;
					if (h >= '0' && h <= '9') code |= static_cast<unsigned int>(h - '0');
					else if (h >= 'a' && h <= 'f') code |= static_cast<unsigned int>(h - 'a' + 10);
					else if (h >= 'A' && h <= 'F') code |= static_cast<unsigned int>(h - 'A' + 10);
					else return false;
				}
				// Encode as UTF-8. Surrogate pairs are emitted individually;
				// the launcher's own files never contain them.
				if (code < 0x80)
				{
					out.push_back(static_cast<char>(code));
				}
				else if (code < 0x800)
				{
					out.push_back(static_cast<char>(0xC0 | (code >> 6)));
					out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
				}
				else
				{
					out.push_back(static_cast<char>(0xE0 | (code >> 12)));
					out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
					out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
				}
				break;
			}
			default:
				return false;
			}
		}
		return false;
	}

	bool ParseNumber(Json& out)
	{
		const char* start = cursor_;
		char* stop = nullptr;
		const double value = std::strtod(cursor_, &stop);
		if (stop == start)
			return false;
		cursor_ = stop;
		out = Json(value);
		return true;
	}

	const char* cursor_;
	const char* end_;
};

} // namespace

Json Json::MakeArray()
{
	Json value;
	value.type_ = Type::Array;
	return value;
}

Json Json::MakeObject()
{
	Json value;
	value.type_ = Type::Object;
	return value;
}

bool Json::AsBool(bool fallback) const
{
	return type_ == Type::Bool ? bool_ : fallback;
}

double Json::AsNumber(double fallback) const
{
	return type_ == Type::Number ? number_ : fallback;
}

int Json::AsInt(int fallback) const
{
	return type_ == Type::Number ? static_cast<int>(number_) : fallback;
}

std::string Json::AsString(const std::string& fallback) const
{
	return type_ == Type::String ? string_ : fallback;
}

std::size_t Json::Size() const
{
	if (type_ == Type::Array)
		return array_.size();
	if (type_ == Type::Object)
		return object_.size();
	return 0;
}

const Json& Json::operator[](std::size_t index) const
{
	if (type_ == Type::Array && index < array_.size())
		return array_[index];
	return NullValue();
}

const Json& Json::operator[](const std::string& key) const
{
	if (type_ == Type::Object)
	{
		for (const auto& member : object_)
		{
			if (member.first == key)
				return member.second;
		}
	}
	return NullValue();
}

Json& Json::operator[](const std::string& key)
{
	if (type_ != Type::Object)
	{
		type_ = Type::Object;
		object_.clear();
	}
	for (auto& member : object_)
	{
		if (member.first == key)
			return member.second;
	}
	object_.emplace_back(key, Json());
	return object_.back().second;
}

Json& Json::operator[](std::size_t index)
{
	if (type_ != Type::Array)
	{
		type_ = Type::Array;
		array_.clear();
	}
	if (index >= array_.size())
		array_.resize(index + 1);
	return array_[index];
}

void Json::Push(Json value)
{
	if (type_ != Type::Array)
	{
		type_ = Type::Array;
		array_.clear();
	}
	array_.push_back(std::move(value));
}

bool Json::Has(const std::string& key) const
{
	if (type_ != Type::Object)
		return false;
	for (const auto& member : object_)
	{
		if (member.first == key)
			return true;
	}
	return false;
}

bool Json::Parse(const std::string& text, Json& out)
{
	Parser parser(text);
	Json value;
	if (!parser.Parse(value))
		return false;
	out = std::move(value);
	return true;
}

std::string Json::Dump(int indent) const
{
	std::string out;
	DumpInto(out, indent, 0);
	return out;
}

void Json::DumpInto(std::string& out, int indent, int depth) const
{
	const std::string pad = indent > 0 ? std::string(static_cast<std::size_t>(indent) * (depth + 1), ' ') : std::string();
	const std::string pad_close = indent > 0 ? std::string(static_cast<std::size_t>(indent) * depth, ' ') : std::string();
	const char* newline = indent > 0 ? "\n" : "";

	switch (type_)
	{
	case Type::Null: out += "null"; break;
	case Type::Bool: out += bool_ ? "true" : "false"; break;
	case Type::Number: out += NumberToString(number_); break;
	case Type::String: AppendEscaped(out, string_); break;

	case Type::Array:
	{
		if (array_.empty())
		{
			out += "[]";
			break;
		}
		out += "[";
		out += newline;
		for (std::size_t i = 0; i < array_.size(); ++i)
		{
			out += pad;
			array_[i].DumpInto(out, indent, depth + 1);
			if (i + 1 < array_.size())
				out += ",";
			out += newline;
		}
		out += pad_close;
		out += "]";
		break;
	}

	case Type::Object:
	{
		if (object_.empty())
		{
			out += "{}";
			break;
		}
		out += "{";
		out += newline;
		for (std::size_t i = 0; i < object_.size(); ++i)
		{
			out += pad;
			AppendEscaped(out, object_[i].first);
			out += ":";
			if (indent > 0)
				out += " ";
			object_[i].second.DumpInto(out, indent, depth + 1);
			if (i + 1 < object_.size())
				out += ",";
			out += newline;
		}
		out += pad_close;
		out += "}";
		break;
	}
	}
}

} // namespace se
