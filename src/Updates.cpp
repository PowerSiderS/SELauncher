/*
 * Updates.cpp
 */
#include "Updates.h"

#include <algorithm>
#include <cstdio>

#include "Json.h"
#include "Platform.h"

namespace se {

namespace {

std::vector<int> ParseComponents(const std::string& version)
{
	std::vector<int> parts;
	int current = 0;
	bool has_digit = false;
	for (const char ch : version)
	{
		if (ch >= '0' && ch <= '9')
		{
			current = current * 10 + (ch - '0');
			has_digit = true;
		}
		else if (ch == '.')
		{
			parts.push_back(has_digit ? current : 0);
			current = 0;
			has_digit = false;
		}
	}
	parts.push_back(has_digit ? current : 0);
	return parts;
}

// Turns a "DD-MM-YYYY" date into a sortable YYYYMMDD integer. Anything that
// does not look like a date sorts to the bottom.
int DateKey(const std::string& date)
{
	int day = 0;
	int month = 0;
	int year = 0;
	if (std::sscanf(date.c_str(), "%d-%d-%d", &day, &month, &year) != 3)
		return 0;
	return year * 10000 + month * 100 + day;
}

// A small, plausible starting catalogue so the Updates tab is never empty.
std::vector<UpdateEntry> BuildDefaultCatalog()
{
	auto make = [](const char* version, const char* date, const char* channel, const char* title, bool launcher,
		long long size_kb, std::vector<std::string> changes) {
		UpdateEntry entry;
		entry.version = version;
		entry.date = date;
		entry.channel = channel;
		entry.title = title;
		entry.launcher = launcher;
		entry.size_kb = size_kb;
		entry.changes = std::move(changes);
		return entry;
	};

	std::vector<UpdateEntry> entries;
	entries.push_back(make("1.0.1", "05-04-2026", "stable", "Launcher 1.0.1", true, 26010, {
		"Added a resolution picker with presets and custom values.",
		"Fixed argument quoting when the install folder contains spaces.",
		"The launcher now remembers the last tab you were on.",
	}));
	entries.push_back(make("1.0.0", "01-04-2026", "stable", "Launcher 1.0.0", true, 20480, {
		"First public build of the SE Launcher.",
	}));
	entries.push_back(make("1.2.0", "03-04-2026", "stable", "Game files 1.2.0", false, 430285, {
		"Added a new audio output system based on XAudio2.",
		"Added bicubic filtering for lightmaps via the new console variable.",
		"Reworked the server browser backend and its favourites handling.",
		"Improved prediction of repulsion from movable physics props.",
		"Improved lighting for objects attached to players in dark areas.",
		"Improved loading of inventory skin textures, reducing the FPS impact.",
		"Improved performance on high-load servers with a large player count.",
		"Improved translucent world object rendering, roughly 50% faster on one overloaded map.",
		"Improved ragdoll removal with an adjustable smooth-hide delay.",
	}));
	entries.push_back(make("1.1.0", "01-04-2026", "stable", "Game files 1.1.0", false, 409600, {
		"Added an experimental renderer, opt-in through the command line.",
		"Fixed voice chat cutting out when the map changes.",
	}));
	entries.push_back(make("1.0.0", "31-03-2026", "stable", "Game files 1.0.0", false, 398500, {
		"Initial release of the Source Advanced client.",
	}));
	return entries;
}

UpdateEntry EntryFromJson(const Json& node)
{
	UpdateEntry entry;
	entry.version = node["version"].AsString("0.0.0");
	entry.date = node["date"].AsString("");
	entry.channel = node["channel"].AsString("stable");
	entry.title = node["title"].AsString("");
	entry.launcher = node["kind"].AsString("game") == "launcher";
	entry.size_kb = node["size_kb"].AsInt(0);
	entry.manifest = node["manifest"].AsString();

	const Json& changes = node["changes"];
	for (std::size_t i = 0; i < changes.Size(); ++i)
		entry.changes.push_back(changes[i].AsString(""));
	return entry;
}

Json EntryToJson(const UpdateEntry& entry)
{
	Json node = Json::MakeObject();
	node["version"] = entry.version;
	node["date"] = entry.date;
	node["channel"] = entry.channel;
	node["title"] = entry.title;
	node["kind"] = entry.launcher ? "launcher" : "game";
	node["size_kb"] = static_cast<int>(entry.size_kb);
	node["manifest"] = entry.manifest;

	Json changes = Json::MakeArray();
	for (const std::string& line : entry.changes)
		changes.Push(Json(line));
	node["changes"] = std::move(changes);
	return node;
}

} // namespace

int CompareVersions(const std::string& a, const std::string& b)
{
	const std::vector<int> left = ParseComponents(a);
	const std::vector<int> right = ParseComponents(b);
	const std::size_t count = (std::max)(left.size(), right.size());
	for (std::size_t i = 0; i < count; ++i)
	{
		const int l = i < left.size() ? left[i] : 0;
		const int r = i < right.size() ? right[i] : 0;
		if (l != r)
			return l < r ? -1 : 1;
	}
	return 0;
}

bool UpdateDatabase::LoadFromJson(const std::string& text)
{
	entries_.clear();

	Json root;
	if (Json::Parse(text, root) && root.IsObject())
	{
		const Json& list = root["updates"];
		for (std::size_t i = 0; i < list.Size(); ++i)
			entries_.push_back(EntryFromJson(list[i]));
	}

	return !entries_.empty();
}

void UpdateDatabase::Load(const std::string& path)
{
	entries_.clear();

	std::string text;
	if (ReadTextFile(path, text))
		LoadFromJson(text);

	if (entries_.empty())
	{
		entries_ = BuildDefaultCatalog();
		Save(path);
	}
}

bool UpdateDatabase::Save(const std::string& path) const
{
	Json root = Json::MakeObject();
	Json list = Json::MakeArray();
	for (const UpdateEntry& entry : entries_)
		list.Push(EntryToJson(entry));
	root["updates"] = std::move(list);

	return WriteTextFile(path, root.Dump(2) + "\n");
}

std::vector<std::size_t> UpdateDatabase::OrderNewestFirst() const
{
	std::vector<std::size_t> order(entries_.size());
	for (std::size_t i = 0; i < order.size(); ++i)
		order[i] = i;

	// Newest date first (dates are "DD-MM-YYYY"); fall back to the version
	// number when two entries share a date.
	std::stable_sort(order.begin(), order.end(), [this](std::size_t a, std::size_t b) {
		const int left = DateKey(entries_[a].date);
		const int right = DateKey(entries_[b].date);
		if (left != right)
			return left > right;
		return CompareVersions(entries_[a].version, entries_[b].version) > 0;
	});
	return order;
}

const UpdateEntry* UpdateDatabase::Latest(bool launcher) const
{
	const UpdateEntry* latest = nullptr;
	for (const UpdateEntry& entry : entries_)
	{
		if (entry.launcher != launcher)
			continue;
		if (!latest || CompareVersions(entry.version, latest->version) > 0)
			latest = &entry;
	}
	return latest;
}

std::size_t UpdateDatabase::Fabricate(bool launcher)
{
	// Find the highest version of this kind to build on top of.
	std::string base = "1.0.0";
	for (const UpdateEntry& entry : entries_)
	{
		if (entry.launcher == launcher && CompareVersions(entry.version, base) > 0)
			base = entry.version;
	}

	std::vector<int> parts = ParseComponents(base);
	while (parts.size() < 3)
		parts.push_back(0);
	parts[2] += 1;

	char version[32];
	std::snprintf(version, sizeof(version), "%d.%d.%d", parts[0], parts[1], parts[2]);

	UpdateEntry entry;
	entry.version = version;
	entry.launcher = launcher;
	entry.channel = "stable";
	entry.date = "05-04-2026";
	entry.title = std::string(launcher ? "Launcher " : "Game files ") + version;
	entry.size_kb = launcher ? 26010 : 430285;
	entry.changes = {
		"Fabricated update created by the developer trigger.",
		"Changelog entries here would come from the update database.",
	};

	entries_.push_back(entry);
	return entries_.size() - 1;
}

} // namespace se
