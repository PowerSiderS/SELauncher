/*
 * Updates.h
 *
 * The update catalogue shown on the Updates tab. In this build the catalogue
 * is a local JSON "database" (an emulated server) that the launcher seeds on
 * first run and can grow with the developer trigger.
 */
#pragma once

#include <cstddef>
#include <string>
#include <vector>

namespace se {

struct UpdateEntry {
	std::string version;
	std::string date;
	std::string channel;
	std::string title;
	std::vector<std::string> changes;
	long long size_kb = 0;
	bool launcher = false; // true = launcher update, false = game files
};

// Numeric, component-wise comparison ("1.10.0" > "1.9.2"). Returns <0, 0 or >0.
int CompareVersions(const std::string& a, const std::string& b);

class UpdateDatabase {
public:
	// Loads the catalogue from `path`. If the file is missing or unreadable a
	// default catalogue is created in memory and written back.
	void Load(const std::string& path);
	bool Save(const std::string& path) const;

	const std::vector<UpdateEntry>& Entries() const { return entries_; }

	// Indices of every entry, newest first.
	std::vector<std::size_t> OrderNewestFirst() const;

	// Newest entry of the given kind, or nullptr when the catalogue is empty.
	const UpdateEntry* Latest(bool launcher) const;

	// Appends a fabricated update (developer trigger) and returns its index.
	std::size_t Fabricate(bool launcher);

private:
	std::vector<UpdateEntry> entries_;
};

} // namespace se
