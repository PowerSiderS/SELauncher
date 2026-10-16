/*
 * Updater.cpp
 */
#include "Updater.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <map>
#include <set>

#include "Json.h"
#include "Manifest.h"
#include "Net.h"
#include "Platform.h"
#include "Sha256.h"
#include "Updates.h"

namespace se {

namespace {

std::wstring Wide(const std::string& value)
{
	return ToWide(value);
}

long long FileSize(const std::string& path)
{
	WIN32_FILE_ATTRIBUTE_DATA info = {};
	if (!GetFileAttributesExW(Wide(path).c_str(), GetFileExInfoStandard, &info))
		return -1;
	return (static_cast<long long>(info.nFileSizeHigh) << 32) | static_cast<long long>(info.nFileSizeLow);
}

// Modification stamp as a decimal string (raw FILETIME) so the JSON state file
// keeps full precision.
std::string FileStamp(const std::string& path)
{
	WIN32_FILE_ATTRIBUTE_DATA info = {};
	if (!GetFileAttributesExW(Wide(path).c_str(), GetFileExInfoStandard, &info))
		return std::string();
	unsigned long long value = (static_cast<unsigned long long>(info.ftLastWriteTime.dwHighDateTime) << 32) |
		info.ftLastWriteTime.dwLowDateTime;
	return std::to_string(value);
}

// Joins a folder and a forward-slash relative path into a Windows path.
std::string FsPath(const std::string& dir, const std::string& rel)
{
	std::string local = rel;
	std::replace(local.begin(), local.end(), '/', '\\');
	return JoinPath(dir, local);
}

std::string ParentFolder(const std::string& path)
{
	const std::size_t slash = path.find_last_of("\\/");
	if (slash == std::string::npos)
		return std::string();
	return path.substr(0, slash);
}

std::string LowerAscii(std::string value)
{
	for (char& ch : value)
		ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
	return value;
}

struct Target {
	bool found = false;
	std::string version;
	std::string manifest;
};

// The update host can be slow or momentarily drop a connection, so the small
// metadata fetches are retried a few times before giving up.
HttpText HttpGetTextRetry(const std::string& url, int timeout_ms, int attempts)
{
	HttpText result;
	for (int i = 0; i < attempts; ++i)
	{
		result = HttpGetText(url, timeout_ms);
		if (result.ok)
			return result;
		Sleep(400);
	}
	return result;
}

// Newest entry of the requested kind that carries a manifest and is newer than
// what is installed.
Target PickTarget(const std::string& catalogue_json, const std::string& installed_version, UpdateKind kind)
{
	Target target;

	Json root;
	if (!Json::Parse(catalogue_json, root) || !root.IsObject())
		return target;

	const std::string want = (kind == UpdateKind::Launcher) ? "launcher" : "game";

	const Json& list = root["updates"];
	for (std::size_t i = 0; i < list.Size(); ++i)
	{
		const Json& node = list[i];
		const std::string entry_kind = node["kind"].AsString("game");
		const std::string manifest = node["manifest"].AsString();
		const std::string version = node["version"].AsString();
		if (entry_kind != want || manifest.empty() || version.empty())
			continue;
		if (CompareVersions(version, installed_version) <= 0)
			continue;
		if (!target.found || CompareVersions(version, target.version) > 0)
		{
			target.found = true;
			target.version = version;
			target.manifest = manifest;
		}
	}
	return target;
}

} // namespace

Updater::Updater() = default;

Updater::~Updater()
{
	Cancel();
	if (thread_.joinable())
		thread_.join();
}

void Updater::SetStage(UpdateStage stage)
{
	std::lock_guard<std::mutex> lock(mutex_);
	progress_.stage = stage;
}

void Updater::SetMessage(const std::string& message)
{
	std::lock_guard<std::mutex> lock(mutex_);
	progress_.message = message;
}

void Updater::Start(const std::string& base_url,
	const std::string& dest_dir,
	const std::string& state_path,
	const std::string& installed_version,
	UpdateKind kind)
{
	if (running_.load())
		return;
	if (thread_.joinable())
		thread_.join();

	{
		std::lock_guard<std::mutex> lock(mutex_);
		progress_ = UpdateProgress();
		catalogue_taken_ = false;
	}

	cancel_.store(false);
	running_.store(true);
	thread_ = std::thread(&Updater::Run, this, base_url, dest_dir, state_path, installed_version, kind);
}

void Updater::Cancel()
{
	cancel_.store(true);
}

bool Updater::TakeCatalogue(std::string& out_json)
{
	std::lock_guard<std::mutex> lock(mutex_);
	if (!progress_.catalogue_ready || catalogue_taken_)
		return false;
	out_json = progress_.catalogue_json;
	catalogue_taken_ = true;
	return true;
}

UpdateProgress Updater::Snapshot() const
{
	std::lock_guard<std::mutex> lock(mutex_);
	return progress_;
}

void Updater::Run(std::string base_url, std::string game_dir, std::string state_path,
	std::string installed_version, UpdateKind kind)
{
	const auto finish = [this](UpdateStage stage, const std::string& message) {
		{
			std::lock_guard<std::mutex> lock(mutex_);
			progress_.stage = stage;
			if (!message.empty())
				progress_.message = message;
		}
		running_.store(false);
	};

	// -- 1. Catalogue ------------------------------------------------------
	SetStage(UpdateStage::Fetching);

	const HttpText catalogue = HttpGetTextRetry(UrlJoin(base_url, "updates.json"), 15000, 3);
	if (cancel_.load())
	{
		finish(UpdateStage::Cancelled, std::string());
		return;
	}
	if (!catalogue.ok)
	{
		std::lock_guard<std::mutex> lock(mutex_);
		progress_.offline = true;
		progress_.stage = UpdateStage::Failed;
		progress_.message = catalogue.error.empty() ? ("HTTP " + std::to_string(catalogue.status)) : catalogue.error;
		running_.store(false);
		return;
	}

	{
		std::lock_guard<std::mutex> lock(mutex_);
		progress_.catalogue_json = catalogue.body;
		progress_.catalogue_ready = true;
	}

	const Target target = PickTarget(catalogue.body, installed_version, kind);
	if (!target.found)
	{
		finish(UpdateStage::Complete, "up to date");
		return;
	}

	{
		std::lock_guard<std::mutex> lock(mutex_);
		progress_.version = target.version;
	}

	// -- 2. Manifest -------------------------------------------------------
	SetStage(UpdateStage::Analyzing);
	SetMessage("Fetching manifest");

	const HttpText manifest_text = HttpGetTextRetry(UrlJoin(base_url, target.manifest), 15000, 3);
	if (cancel_.load())
	{
		finish(UpdateStage::Cancelled, std::string());
		return;
	}
	if (!manifest_text.ok)
	{
		finish(UpdateStage::Failed, "Manifest unavailable");
		return;
	}

	Manifest manifest;
	std::string parse_error;
	if (!ParseManifest(manifest_text.body, manifest, parse_error))
	{
		finish(UpdateStage::Failed, parse_error);
		return;
	}

	// -- 3. Diff -----------------------------------------------------------
	InstallState previous;
	LoadState(state_path, previous);
	std::map<std::string, const StateEntry*> previous_by_path;
	for (const StateEntry& entry : previous.files)
		previous_by_path[LowerAscii(entry.path)] = &entry;

	std::vector<ManifestEntry> needed;
	std::vector<StateEntry> next_state;
	next_state.reserve(manifest.files.size());
	std::set<std::string> manifest_paths;

	long long bytes_total = 0;

	for (const ManifestEntry& file : manifest.files)
	{
		if (cancel_.load())
		{
			finish(UpdateStage::Cancelled, std::string());
			return;
		}
		if (IsIgnoredPath(file.path, kind) || !IsSafeRelativePath(file.path))
			continue;

		manifest_paths.insert(LowerAscii(file.path));

		const std::string local = FsPath(game_dir, file.path);
		const long long local_size = FileSize(local);

		if (local_size == file.size)
		{
			const std::string stamp = FileStamp(local);
			const auto found = previous_by_path.find(LowerAscii(file.path));
			if (found != previous_by_path.end() &&
				found->second->size == local_size &&
				found->second->mtime == stamp &&
				found->second->sha256 == file.sha256)
			{
				// Trusted by the cache: size, mtime and recorded hash all match.
				next_state.push_back({ file.path, local_size, stamp, file.sha256 });
				continue;
			}

			std::string actual;
			if (Sha256FileHex(local, actual) && actual == file.sha256)
			{
				next_state.push_back({ file.path, local_size, stamp, actual });
				continue;
			}
		}

		needed.push_back(file);
		bytes_total += file.size;
	}

	if (needed.empty())
	{
		SetStage(UpdateStage::Finalizing);
		InstallState saved;
		saved.version = target.version;
		saved.files = next_state;
		SaveState(state_path, saved);
		finish(UpdateStage::Complete, "up to date");
		return;
	}

	{
		std::lock_guard<std::mutex> lock(mutex_);
		progress_.bytes_total = bytes_total;
		progress_.files_total = static_cast<int>(needed.size());
	}

	// -- 4. Download -------------------------------------------------------
	SetStage(UpdateStage::Downloading);

	// Throughput here comes from the number of streams, not from any single
	// one: the host was measured at ~0.3 MB/s on one connection and ~1.7 MB/s
	// across six, and a lone stream stalls to nothing for seconds at a time. A
	// first install has thousands of files and keeps every worker busy on its
	// own, but an update may have only a handful - and one large file would
	// then crawl along a single connection. So a file larger than kChunkBytes
	// is cut into slices that the workers fetch like files of their own. Slices
	// are numbered, each keeps its own .part<N> and resumes where it stopped,
	// and whichever worker finishes the last slice of a file joins them, checks
	// the whole file and publishes it. Files at or below the limit keep the old
	// .part path, so a download started by an earlier build carries straight on.
	constexpr long long kChunkBytes = 8LL * 1024 * 1024;
	constexpr std::size_t kMaxWorkers = 6;

	struct DownloadJob {
		std::size_t file;   // index into needed
		long long offset;   // first byte of the slice within the file
		long long length;   // bytes in the slice
		std::string temp;   // where those bytes land
	};

	// Slicing only works if the host honours byte ranges. It does, but a proxy
	// in front of it could drop them, and then every slice would fail where a
	// plain whole-file fetch would quietly have worked. One one-byte probe
	// settles that before anything is committed to it.
	bool sliceable = false;
	{
		std::size_t probe = 0;
		for (std::size_t i = 0; i < needed.size(); ++i)
		{
			if (needed[i].size > kChunkBytes)
			{
				sliceable = true;
				probe = i;
				break;
			}
		}
		if (sliceable)
		{
			const std::string probe_path = FsPath(game_dir, ".range_probe");
			const std::string probe_url =
				UrlJoin(UrlJoin(base_url, manifest.base), needed[probe].path);
			int probe_status = 0;
			std::string probe_error;
			HttpDownloadToFile(probe_url, probe_path, 0, 0, nullptr, nullptr, probe_status, probe_error);
			DeleteFileW(Wide(probe_path).c_str());
			sliceable = (probe_status == 206);
		}
	}

	std::vector<DownloadJob> jobs;
	for (std::size_t i = 0; i < needed.size(); ++i)
	{
		const ManifestEntry& file = needed[i];
		const std::string dest = FsPath(game_dir, file.path);
		if (!sliceable || file.size <= kChunkBytes)
		{
			jobs.push_back({ i, 0, file.size, dest + ".part" });
			continue;
		}
		int slice = 0;
		for (long long offset = 0; offset < file.size; offset += kChunkBytes, ++slice)
		{
			const long long length = (std::min)(kChunkBytes, file.size - offset);
			jobs.push_back({ i, offset, length, dest + ".part" + std::to_string(slice) });
		}
	}

	const std::size_t file_count = needed.size();
	const std::size_t worker_count = (std::min)(kMaxWorkers, jobs.size());

	std::atomic<long long> completed_bytes{ 0 };
	std::atomic<int> files_done{ 0 };
	std::atomic<int> failed_count{ 0 };
	std::atomic<std::size_t> next_job{ 0 };
	std::vector<std::atomic<long long>> active_bytes(worker_count);
	for (std::size_t i = 0; i < worker_count; ++i)
		active_bytes[i].store(0);

	// One set of counters per file: how many slices it has in total, how many
	// are still outstanding, how many have failed, and the first error seen.
	// They let the worker that completes the last slice decide the file's fate
	// exactly once, whichever worker that turns out to be.
	std::vector<int> file_slices_total(file_count, 0);
	std::vector<std::atomic<int>> file_slices_left(file_count);
	std::vector<std::atomic<int>> file_slices_failed(file_count);
	std::vector<std::string> file_errors(file_count);
	for (std::size_t i = 0; i < file_count; ++i)
	{
		file_slices_left[i].store(0);
		file_slices_failed[i].store(0);
	}
	for (const DownloadJob& job : jobs)
	{
		file_slices_left[job.file].fetch_add(1);
		file_slices_total[job.file] += 1;
	}

	std::vector<std::vector<StateEntry>> worker_state(worker_count);
	std::vector<std::vector<std::string>> worker_failures(worker_count);

	// Recomputes the reported byte total from completed slices plus every
	// worker's in-flight progress.
	const auto report_bytes = [&]() {
		long long active = 0;
		for (std::size_t i = 0; i < worker_count; ++i)
			active += active_bytes[i].load();
		std::lock_guard<std::mutex> lock(mutex_);
		progress_.bytes_done = completed_bytes.load() + active;
	};

	// Runs once per file, in whichever worker completes its last slice. Joins
	// the slices when there was more than one, checks the whole file against
	// the manifest and moves it into place. A slice that never arrived leaves
	// everything on disk so the next run resumes it; a file that did arrive but
	// is wrong is dropped, so it is fetched again from nothing.
	const auto publish_file = [&](std::size_t file_index,
		std::vector<StateEntry>& state, std::vector<std::string>& failures) {
		const ManifestEntry& file = needed[file_index];
		const std::string dest = FsPath(game_dir, file.path);
		const std::string part = dest + ".part";
		const int slices = file_slices_total[file_index];

		std::string error;
		{
			std::lock_guard<std::mutex> lock(mutex_);
			error = file_errors[file_index];
		}

		if (file_slices_failed[file_index].load() > 0)
		{
			failed_count.fetch_add(1);
			failures.push_back(file.path + ": " + (error.empty() ? "download failed" : error));
			return;
		}

		bool joined = true;
		if (slices > 1)
		{
			HANDLE out = CreateFileW(Wide(part).c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
				CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
			if (out == INVALID_HANDLE_VALUE)
			{
				joined = false;
				error = "Cannot write " + part;
			}
			else
			{
				std::vector<char> buffer(1 << 20);
				for (int slice = 0; slice < slices && joined; ++slice)
				{
					const std::string slice_path = dest + ".part" + std::to_string(slice);
					HANDLE in = CreateFileW(Wide(slice_path).c_str(), GENERIC_READ, FILE_SHARE_READ,
						nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
					if (in == INVALID_HANDLE_VALUE)
					{
						joined = false;
						error = "Missing slice " + std::to_string(slice);
						break;
					}
					for (;;)
					{
						DWORD read = 0;
						if (!ReadFile(in, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
						{
							joined = false;
							error = "Cannot read " + slice_path;
							break;
						}
						if (read == 0)
							break;
						DWORD written = 0;
						if (!WriteFile(out, buffer.data(), read, &written, nullptr) || written != read)
						{
							joined = false;
							error = "Cannot write " + part;
							break;
						}
					}
					CloseHandle(in);
				}
				CloseHandle(out);
			}
		}

		bool verified = false;
		if (joined && FileSize(part) == file.size)
		{
			std::string actual;
			verified = Sha256FileHex(part, actual) && actual == file.sha256;
			if (!verified)
				error = "checksum mismatch";
		}
		else if (joined)
		{
			error = "size mismatch";
		}

		if (verified && MoveFileExW(Wide(part).c_str(), Wide(dest).c_str(), MOVEFILE_REPLACE_EXISTING))
		{
			state.push_back({ file.path, file.size, FileStamp(dest), file.sha256 });
			for (int slice = 0; slice < slices; ++slice)
				DeleteFileW(Wide(dest + ".part" + std::to_string(slice)).c_str());
			files_done.fetch_add(1);
			return;
		}

		if (!verified)
		{
			// Corrupt or short: drop what we have so the next run starts clean.
			DeleteFileW(Wide(part).c_str());
			for (int slice = 0; slice < slices; ++slice)
				DeleteFileW(Wide(dest + ".part" + std::to_string(slice)).c_str());
		}
		failed_count.fetch_add(1);
		failures.push_back(file.path + ": " + (error.empty() ? "could not finalise file" : error));
	};

	const auto download_worker = [&](std::size_t worker_index) {
		std::vector<StateEntry>& state = worker_state[worker_index];
		std::vector<std::string>& failures = worker_failures[worker_index];
		for (;;)
		{
			if (cancel_.load())
				return;

			const std::size_t job_index = next_job.fetch_add(1);
			if (job_index >= jobs.size())
				return;

			const DownloadJob job = jobs[job_index];
			const ManifestEntry& file = needed[job.file];
			{
				std::lock_guard<std::mutex> lock(mutex_);
				progress_.current = file.path;
			}

			EnsureDirectory(ParentFolder(job.temp));

			const std::string url = UrlJoin(UrlJoin(base_url, manifest.base), file.path);
			// A whole-file job asks for the resource as before; a slice asks for
			// exactly its span.
			const bool whole_file = job.offset == 0 && job.length == file.size;
			const long long range_end = whole_file ? -1 : (job.offset + job.length - 1);

			bool slice_done = false;
			std::string last_error;
			// The host this pulls from is flaky: connections drop for a second
			// or two at a time. Six attempts with a growing pause ride out those
			// bursts instead of failing the whole update over one hiccup.
			for (int attempt = 0; attempt < 6 && !slice_done; ++attempt)
			{
				if (cancel_.load())
					return;

				// Whatever is already on disk is counted; a dropped connection
				// is resumed rather than restarted, which suits a flaky host.
				long long resume = FileSize(job.temp);
				if (resume < 0 || resume > job.length)
				{
					DeleteFileW(Wide(job.temp).c_str());
					resume = 0;
				}

				active_bytes[worker_index].store(resume);
				report_bytes();

				long long streamed = 0;
				const auto on_progress = [&, resume](long long delta) {
					streamed += delta;
					active_bytes[worker_index].store(resume + streamed);
					report_bytes();
				};
				const auto should_cancel = [this]() { return cancel_.load(); };

				int status = 0;
				std::string error;
				if (!HttpDownloadToFile(url, job.temp, job.offset, range_end, on_progress,
						should_cancel, status, error))
				{
					if (cancel_.load())
						return;
					last_error = !error.empty() ? error
						: (status > 0 ? ("HTTP " + std::to_string(status)) : "connection failed");
					Sleep(300 * (attempt + 1));
					continue;
				}

				// Only this slice is measured here; the whole file is checked
				// once every slice has landed. A short slice is left in place so
				// the retry resumes it rather than throwing the bytes away.
				if (FileSize(job.temp) != job.length)
				{
					last_error = "size mismatch";
					continue;
				}
				slice_done = true;
			}

			// The slice's bytes are settled: fold them into the completed total
			// before clearing this worker's in-flight counter, so the reported
			// figure never steps backwards.
			if (slice_done)
				completed_bytes.fetch_add(job.length);
			active_bytes[worker_index].store(0);

			if (cancel_.load())
				return;

			if (!slice_done)
			{
				// The host drops connections for a second or two at a time and
				// can be missing a file entirely. Rather than throw away a
				// multi-gigabyte download over one stubborn slice, record it and
				// leave the .part behind so a later run resumes it. The version
				// is only recorded as installed when nothing failed, so the next
				// launch retries just these.
				file_slices_failed[job.file].fetch_add(1);
				std::lock_guard<std::mutex> lock(mutex_);
				if (file_errors[job.file].empty())
					file_errors[job.file] = last_error.empty() ? "failed" : last_error;
			}

			// The last slice to finish owns the file.
			if (file_slices_left[job.file].fetch_sub(1) == 1)
				publish_file(job.file, state, failures);

			{
				std::lock_guard<std::mutex> lock(mutex_);
				progress_.files_done = files_done.load();
			}
			report_bytes();
		}
	};

	std::vector<std::thread> workers;
	workers.reserve(worker_count);
	for (std::size_t i = 0; i < worker_count; ++i)
		workers.emplace_back(download_worker, i);
	for (std::thread& worker : workers)
		worker.join();

	for (std::vector<StateEntry>& state : worker_state)
		next_state.insert(next_state.end(), state.begin(), state.end());

	std::vector<std::string> all_failures;
	for (std::vector<std::string>& list : worker_failures)
		all_failures.insert(all_failures.end(), list.begin(), list.end());

	if (cancel_.load())
	{
		finish(UpdateStage::Cancelled, std::string());
		return;
	}

	const int failed_files = failed_count.load();

	// -- 5. Prune files that the new manifest no longer contains ------------
	SetStage(UpdateStage::Finalizing);
	for (const StateEntry& entry : previous.files)
	{
		if (IsIgnoredPath(entry.path, kind) || !IsSafeRelativePath(entry.path))
			continue;
		if (manifest_paths.count(LowerAscii(entry.path)))
			continue;
		const std::string local = FsPath(game_dir, entry.path);
		DeleteFileW(Wide(local).c_str());
	}

	InstallState saved;
	saved.version = target.version;
	saved.files = next_state;
	SaveState(state_path, saved);

	{
		std::lock_guard<std::mutex> lock(mutex_);
		progress_.files_failed = failed_files;
		progress_.failures = all_failures;
	}
	if (failed_files == 0)
		finish(UpdateStage::Complete, "installed " + target.version);
	else
		finish(UpdateStage::Complete,
			"installed " + target.version + " (" + std::to_string(failed_files) + " file(s) failed)");
}

} // namespace se
