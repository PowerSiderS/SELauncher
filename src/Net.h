/*
 * Net.h
 *
 * A minimal WinHTTP client for the update system. WinHTTP ships with Windows,
 * so the launcher gains real networking without adding a third-party library.
 * Two operations are needed: fetch a small text resource (the catalogue and
 * the per-version manifests) and stream a large file to disk with progress,
 * resume (HTTP Range) and cancellation.
 */
#pragma once

#include <functional>
#include <string>

namespace se {

struct HttpText {
	bool ok = false;
	int status = 0;
	std::string body; // response body on success
	std::string error;
};

// GETs `url` and returns the body. Intended for small resources (JSON).
HttpText HttpGetText(const std::string& url, int timeout_ms = 20000);

// Fetches a byte span of `url` into `dest_path` (its parent folder must already
// exist). The span is [range_start, range_end] of the resource; pass range_end
// < 0 to mean "to the end of it".
//   Whatever `dest_path` already holds is treated as a prefix of that span: the
//   file is appended to and the request resumes right after it, so a dropped
//   connection costs only the bytes that were in flight. A server that answers
//   200 instead of 206 is understood as ignoring the request and the file is
//   rewritten from scratch.
//   A span with a real end (range_end >= 0) must be answered 206: a 200 would
//   hand back the whole resource, which would be written where one slice
//   belongs and corrupt the file, so that is reported as an error instead.
//   on_progress      called for every chunk written, with that chunk's size.
//   cancel           polled between chunks; return true to abort (null = never).
// Returns true for a 2xx response that finished without error.
bool HttpDownloadToFile(const std::string& url,
	const std::string& dest_path,
	long long range_start,
	long long range_end,
	const std::function<void(long long)>& on_progress,
	const std::function<bool()>& cancel,
	int& out_status,
	std::string& out_error,
	int timeout_ms = 30000);

// Joins a base URL (with or without a trailing slash) and a relative path.
std::string UrlJoin(const std::string& base, const std::string& leaf);

} // namespace se
