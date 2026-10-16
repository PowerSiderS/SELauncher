/*
 * LauncherNotes.h
 *
 * The launcher's own release notes. Unlike the game's, which travel with the
 * update, these are compiled straight into the executable (see
 * resources/launcher_notes.txt and LauncherNotes.gen.cpp.in). Two things fall
 * out of that for free:
 *
 *   - a launcher can only describe versions up to its own, so a release cannot
 *     be read before it is installed;
 *   - no file on disk can be edited to invent or alter the history.
 */
#pragma once

#include <string>
#include <vector>

namespace se {

// The changes listed for `version`, or an empty vector when this build carries
// no notes for it (which is the normal case for a version newer than itself).
std::vector<std::string> LauncherNotesFor(const std::string& version);

// The release this build is, from SE_LAUNCHER_VERSION in CMakeLists.txt. It is
// what a fresh install records as its own launcher version, so it must match
// the version that gets published: a build that reports anything older fetches
// the release it already contains. It is deliberately independent of the notes
// text, which only carries whatever messages you choose to ship.
std::string LauncherVersion();

} // namespace se
