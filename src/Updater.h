/*
 * Updater.h
 *
 * The real update engine. Everything runs on a worker thread so the RmlUi
 * render loop is never blocked; the render thread polls Snapshot() for
 * progress and TakeCatalogue() once for the freshly fetched update list.
 *
 * Flow: fetch updates.json -> pick the newest game entry that has a manifest
 * and is newer than what is installed -> fetch that manifest -> diff against
 * the game folder (size + cached SHA-256) -> download only the changed files
 * with resume -> verify every hash -> prune removed files -> save state.
 */
#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "Manifest.h"

namespace se {

enum class UpdateStage {
	Idle,
	Fetching,    // downloading updates.json
	Analyzing,   // fetching the manifest and diffing
	Downloading, // transferring changed files
	Finalizing,  // pruning removed files, saving state
	Complete,    // finished (possibly with nothing to do)
	Failed,      // see message
	Cancelled
};

struct UpdateProgress {
	UpdateStage stage = UpdateStage::Idle;
	long long bytes_done = 0;
	long long bytes_total = 0;
	int files_done = 0;
	int files_total = 0;
	int files_failed = 0; // files skipped after exhausting retries
	std::vector<std::string> failures; // "path: reason" for each skipped file
	std::string current; // file being transferred
	std::string message; // error or status detail
	std::string version; // target version
	bool catalogue_ready = false;
	std::string catalogue_json; // raw updates.json
	bool offline = false;       // server unreachable
};

class Updater {
public:
	Updater();
	~Updater();

	Updater(const Updater&) = delete;
	Updater& operator=(const Updater&) = delete;

	// Begins a background run. No-op while one is already running. `dest_dir` is
	// the folder the manifest paths are resolved against (the game folder for a
	// game pass, a staging folder for a launcher pass).
	void Start(const std::string& base_url,
		const std::string& dest_dir,
		const std::string& state_path,
		const std::string& installed_version,
		UpdateKind kind = UpdateKind::Game);

	void Cancel();
	bool Running() const { return running_.load(); }

	// Thread-safe progress snapshot.
	UpdateProgress Snapshot() const;

	// Returns the fetched catalogue exactly once (then clears the flag).
	bool TakeCatalogue(std::string& out_json);

private:
	void Run(std::string base_url, std::string dest_dir, std::string state_path, std::string installed_version,
		UpdateKind kind);

	void SetStage(UpdateStage stage);
	void SetMessage(const std::string& message);

	mutable std::mutex mutex_;
	UpdateProgress progress_;
	std::thread thread_;
	std::atomic<bool> cancel_{ false };
	std::atomic<bool> running_{ false };
	bool catalogue_taken_ = false;
};

} // namespace se
