/*
 * LauncherNotes.cpp
 *
 * Reads the block of text that LauncherNotes.gen.cpp embedded into this build.
 * The format is deliberately trivial to edit by hand: a version line, then one
 * change per line, blocks separated by blank lines.
 */
#include "LauncherNotes.h"

#include "Updates.h"

namespace se {

// Defined by the generated LauncherNotes.gen.cpp.
const char* CompiledLauncherNotes();
const char* CompiledLauncherVersion();

namespace {

std::string Trim(const std::string& value)
{
	std::size_t begin = 0;
	std::size_t end = value.size();
	const auto space = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\r'; };
	while (begin < end && space(value[begin]))
		++begin;
	while (end > begin && space(value[end - 1]))
		--end;
	return value.substr(begin, end - begin);
}

// A version line holds nothing but digits and dots, and at least one digit.
bool IsVersionLine(const std::string& line)
{
	bool has_digit = false;
	for (const char ch : line)
	{
		if (ch >= '0' && ch <= '9')
		{
			has_digit = true;
			continue;
		}
		if (ch != '.')
			return false;
	}
	return has_digit;
}

} // namespace

std::string LauncherVersion()
{
	// Baked in by the generated file from SE_LAUNCHER_VERSION in
	// CMakeLists.txt. It is deliberately separate from the notes: the notes
	// are only the messages you choose to ship, and keeping them short must
	// never change what version a fresh install believes it already has.
	const char* version = CompiledLauncherVersion();
	return version ? std::string(version) : std::string();
}

std::vector<std::string> LauncherNotesFor(const std::string& version)
{
	std::vector<std::string> result;
	if (version.empty())
		return result;

	const char* text = CompiledLauncherNotes();
	if (!text)
		return result;

	const std::string buffer(text);
	std::string current_version;

	std::size_t pos = 0;
	while (pos < buffer.size())
	{
		std::size_t end = buffer.find('\n', pos);
		if (end == std::string::npos)
			end = buffer.size();

		const std::string line = Trim(buffer.substr(pos, end - pos));
		pos = end + 1;

		if (line.empty() || line[0] == '#')
			continue;

		if (IsVersionLine(line))
		{
			current_version = line;
			continue;
		}

		if (!current_version.empty() && CompareVersions(current_version, version) == 0)
			result.push_back(line);
	}

	return result;
}

} // namespace se
