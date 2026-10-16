/*
 * Manifest.cpp
 */
#include "Manifest.h"

#include <algorithm>
#include <cctype>

#include "Json.h"
#include "Platform.h"

namespace se {

namespace {

std::string ToLower(std::string value)
{
	for (char& ch : value)
		ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	return value;
}

} // namespace

bool ParseManifest(const std::string& json_text, Manifest& out, std::string& error)
{
	Json root;
	if (!Json::Parse(json_text, root) || !root.IsObject())
	{
		error = "Manifest is not a valid JSON object";
		return false;
	}

	out.version = root["version"].AsString();
	out.base = root["base"].AsString();

	const Json& list = root["files"];
	if (!list.IsArray())
	{
		error = "Manifest has no \"files\" array";
		return false;
	}

	out.files.clear();
	for (std::size_t i = 0; i < list.Size(); ++i)
	{
		const Json& node = list[i];
		ManifestEntry entry;
		entry.path = node["path"].AsString();
		entry.size = static_cast<long long>(node["size"].AsNumber(0));
		entry.sha256 = ToLower(node["sha256"].AsString());
		if (entry.path.empty() || entry.sha256.empty())
			continue;
		out.files.push_back(std::move(entry));
	}

	if (out.files.empty())
	{
		error = "Manifest lists no files";
		return false;
	}
	return true;
}

bool LoadState(const std::string& path, InstallState& out)
{
	out = InstallState();

	std::string text;
	if (!ReadTextFile(path, text))
		return false;

	Json root;
	if (!Json::Parse(text, root) || !root.IsObject())
		return false;

	out.version = root["version"].AsString();
	const Json& list = root["files"];
	if (!list.IsArray())
		return false;

	for (std::size_t i = 0; i < list.Size(); ++i)
	{
		const Json& node = list[i];
		StateEntry entry;
		entry.path = node["path"].AsString();
		entry.size = static_cast<long long>(node["size"].AsNumber(0));
		entry.mtime = node["mtime"].AsString();
		entry.sha256 = ToLower(node["sha256"].AsString());
		if (!entry.path.empty())
			out.files.push_back(std::move(entry));
	}
	return true;
}

bool SaveState(const std::string& path, const InstallState& state)
{
	Json root = Json::MakeObject();
	root["version"] = state.version;

	Json list = Json::MakeArray();
	for (const StateEntry& entry : state.files)
	{
		Json node = Json::MakeObject();
		node["path"] = entry.path;
		node["size"] = static_cast<int>(entry.size > 0 ? entry.size : 0);
		node["mtime"] = entry.mtime;
		node["sha256"] = entry.sha256;
		list.Push(std::move(node));
	}
	root["files"] = std::move(list);

	return WriteTextFile(path, root.Dump(2) + "\n");
}

bool IsIgnoredPath(const std::string& rel, UpdateKind kind)
{
	std::string lower = ToLower(rel);
	while (!lower.empty() && (lower.front() == '/' || lower.front() == '\\'))
		lower.erase(lower.begin());
	std::replace(lower.begin(), lower.end(), '\\', '/');

	if (kind == UpdateKind::Launcher)
	{
		// A launcher bundle legitimately carries SELauncher.exe and SELauncher/,
		// so only the runtime state and the updater's own staging folder are off
		// limits - overwriting those mid-update would corrupt the running copy.
		if (lower == "launcher_config.json" || lower == "engine.log")
			return true;
		if (lower == "selauncher/launcher_config.json" || lower == "selauncher/updates.json" ||
			lower == "selauncher/update_state.json" ||
			lower == "selauncher/launcher_update_state.json" || lower == "selauncher/engine.log")
			return true;
		if (lower.compare(0, 17, "selauncher/update/") == 0)
			return true;
		return false;
	}

	if (lower == "selauncher.exe" || lower == "launcher_config.json" || lower == "engine.log")
		return true;
	if (lower.compare(0, 11, "selauncher/") == 0)
		return true;
	return false;
}

bool IsSafeRelativePath(const std::string& rel)
{
	if (rel.empty() || rel.size() > 260)
		return false;
	if (rel[0] == '/' || rel[0] == '\\')
		return false;
	if (rel.size() >= 2 && rel[1] == ':') // drive letter
		return false;

	// Reject any ".." component.
	std::string normalised = rel;
	std::replace(normalised.begin(), normalised.end(), '\\', '/');
	std::size_t start = 0;
	while (start <= normalised.size())
	{
		const std::size_t slash = normalised.find('/', start);
		const std::string part = normalised.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
		if (part == "..")
			return false;
		if (slash == std::string::npos)
			break;
		start = slash + 1;
	}
	return true;
}

} // namespace se
