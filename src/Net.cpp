/*
 * Net.cpp - WinHTTP implementation of the small update client in Net.h.
 */
#include "Net.h"

#include <windows.h>
#include <winhttp.h>

#include <cstdlib>
#include <cstdio>
#include <string>
#include <vector>

#include "Platform.h"

namespace se {

namespace {

const wchar_t* kUserAgent = L"SELauncher/1.0";

struct UrlParts {
	std::wstring host;
	std::wstring path;
	INTERNET_PORT port = 0;
	bool secure = false;
};

// Percent-encodes a URL path. WinHTTP does not do this for us, and the game
// ships folders such as "Weapons Skins", so raw spaces would otherwise produce
// an invalid request line.
std::string PercentEncodePath(const std::string& path)
{
	static const char* kHex = "0123456789ABCDEF";
	std::string out;
	out.reserve(path.size() + 16);
	for (unsigned char ch : path)
	{
		const bool unreserved =
			(ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
			(ch >= '0' && ch <= '9') ||
			ch == '-' || ch == '.' || ch == '_' || ch == '~' || ch == '/';
		if (unreserved)
		{
			out.push_back(static_cast<char>(ch));
		}
		else
		{
			out.push_back('%');
			out.push_back(kHex[ch >> 4]);
			out.push_back(kHex[ch & 0x0F]);
		}
	}
	return out;
}

bool CrackUrl(const std::string& url, UrlParts& out)
{
	std::string rest = url;
	bool secure = false;
	if (rest.compare(0, 8, "https://") == 0)
	{
		secure = true;
		rest = rest.substr(8);
	}
	else if (rest.compare(0, 7, "http://") == 0)
	{
		rest = rest.substr(7);
	}
	else
	{
		return false;
	}

	std::string authority = rest;
	std::string path = "/";
	const std::size_t slash = rest.find('/');
	if (slash != std::string::npos)
	{
		authority = rest.substr(0, slash);
		path = rest.substr(slash);
	}

	std::string host = authority;
	INTERNET_PORT port = secure ? 443 : 80;
	const std::size_t colon = authority.rfind(':');
	if (colon != std::string::npos)
	{
		host = authority.substr(0, colon);
		port = static_cast<INTERNET_PORT>(std::atoi(authority.c_str() + colon + 1));
	}
	if (host.empty() || port == 0)
		return false;

	out.host = ToWide(host);
	out.path = ToWide(PercentEncodePath(path));
	out.port = port;
	out.secure = secure;
	return true;
}

// Closes whichever handles are non-null. WinHTTP handles tolerate null.
void CloseAll(HINTERNET request, HINTERNET connect, HINTERNET session)
{
	if (request) WinHttpCloseHandle(request);
	if (connect) WinHttpCloseHandle(connect);
	if (session) WinHttpCloseHandle(session);
}

// Size of a file on disk, or -1 when it is not there.
long long FileSizeOrMissing(const std::string& path)
{
	const std::wstring wide = ToWide(path);
	WIN32_FILE_ATTRIBUTE_DATA info{};
	if (!GetFileAttributesExW(wide.c_str(), GetFileExInfoStandard, &info))
		return -1;
	return (static_cast<long long>(info.nFileSizeHigh) << 32) | static_cast<long long>(info.nFileSizeLow);
}

int QueryStatus(HINTERNET request)
{
	DWORD status = 0;
	DWORD length = sizeof(status);
	if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
			WINHTTP_HEADER_NAME_BY_INDEX, &status, &length, WINHTTP_NO_HEADER_INDEX))
	{
		return 0;
	}
	return static_cast<int>(status);
}

} // namespace

std::string UrlJoin(const std::string& base, const std::string& leaf)
{
	std::string result = base;
	if (result.empty())
		return leaf;
	if (result.back() != '/')
		result.push_back('/');
	std::string rel = leaf;
	while (!rel.empty() && rel.front() == '/')
		rel.erase(rel.begin());
	return result + rel;
}

HttpText HttpGetText(const std::string& url, int timeout_ms)
{
	HttpText result;

	UrlParts parts;
	if (!CrackUrl(url, parts))
	{
		result.error = "Invalid URL";
		return result;
	}

	HINTERNET session = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
		WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!session)
	{
		result.error = "WinHttpOpen failed";
		return result;
	}
	WinHttpSetTimeouts(session, timeout_ms, timeout_ms, timeout_ms, timeout_ms);

	HINTERNET connect = WinHttpConnect(session, parts.host.c_str(), parts.port, 0);
	HINTERNET request = connect
		? WinHttpOpenRequest(connect, L"GET", parts.path.c_str(), nullptr, WINHTTP_NO_REFERER,
			WINHTTP_DEFAULT_ACCEPT_TYPES, parts.secure ? WINHTTP_FLAG_SECURE : 0)
		: nullptr;

	if (!request)
	{
		result.error = "WinHttpOpenRequest failed";
		CloseAll(request, connect, session);
		return result;
	}

	if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
		!WinHttpReceiveResponse(request, nullptr))
	{
		result.error = "HTTP request failed";
		CloseAll(request, connect, session);
		return result;
	}

	result.status = QueryStatus(request);

	std::string body;
	for (;;)
	{
		DWORD available = 0;
		if (!WinHttpQueryDataAvailable(request, &available) || available == 0)
			break;
		std::string chunk(available, '\0');
		DWORD read = 0;
		if (!WinHttpReadData(request, &chunk[0], available, &read))
		{
			body.clear();
			break;
		}
		body.append(chunk.data(), read);
	}

	result.body = std::move(body);
	result.ok = result.status >= 200 && result.status < 300;

	CloseAll(request, connect, session);
	return result;
}

bool HttpDownloadToFile(const std::string& url,
	const std::string& dest_path,
	long long range_start,
	long long range_end,
	const std::function<void(long long)>& on_progress,
	const std::function<bool()>& cancel,
	int& out_status,
	std::string& out_error,
	int timeout_ms)
{
	out_status = 0;

	// Whatever is already in the destination is a prefix of the span: that is
	// how far the previous attempt got, and the request picks up after it.
	long long local = FileSizeOrMissing(dest_path);
	if (local < 0 || (range_end >= 0 && local > range_end - range_start + 1))
		local = 0;
	const long long from = range_start + local;

	if (range_end >= 0 && from > range_end)
	{
		// The span is already complete on disk.
		out_status = 206;
		return true;
	}

	UrlParts parts;
	if (!CrackUrl(url, parts))
	{
		out_error = "Invalid URL";
		return false;
	}

	HINTERNET session = WinHttpOpen(kUserAgent, WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
		WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
	if (!session)
	{
		out_error = "WinHttpOpen failed";
		return false;
	}
	WinHttpSetTimeouts(session, 15000, 15000, timeout_ms, timeout_ms);

	HINTERNET connect = WinHttpConnect(session, parts.host.c_str(), parts.port, 0);
	HINTERNET request = connect
		? WinHttpOpenRequest(connect, L"GET", parts.path.c_str(), nullptr, WINHTTP_NO_REFERER,
			WINHTTP_DEFAULT_ACCEPT_TYPES, parts.secure ? WINHTTP_FLAG_SECURE : 0)
		: nullptr;

	if (!request)
	{
		out_error = "WinHttpOpenRequest failed";
		CloseAll(request, connect, session);
		return false;
	}

	if (from > 0 || range_end >= 0)
	{
		wchar_t range[64];
		if (range_end >= 0)
			swprintf(range, 64, L"Range: bytes=%lld-%lld", from, range_end);
		else
			swprintf(range, 64, L"Range: bytes=%lld-", from);
		WinHttpAddRequestHeaders(request, range, static_cast<DWORD>(-1), WINHTTP_ADDREQ_FLAG_ADD);
	}

	if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
		!WinHttpReceiveResponse(request, nullptr))
	{
		out_error = "HTTP request failed";
		CloseAll(request, connect, session);
		return false;
	}

	out_status = QueryStatus(request);
	if (out_status < 200 || out_status >= 300)
	{
		out_error = "HTTP " + std::to_string(out_status);
		CloseAll(request, connect, session);
		return false;
	}

	// A bounded span only makes sense if the server honoured it.
	if (range_end >= 0 && out_status != 206)
	{
		out_error = "Server ignored the byte range";
		CloseAll(request, connect, session);
		return false;
	}

	// 206 = the server honoured the range and we append; anything else means we
	// rewrite the file from scratch (a 200 answer to a ranged request). The
	// destination's own length decides, not `from`: a span can start deep into
	// the resource while its own file is still empty.
	const bool append = (out_status == 206) && local > 0;

	// How many more bytes this request is allowed to produce, so a server that
	// overshoots a span cannot run past its end.
	long long remaining = -1;
	if (range_end >= 0)
		remaining = range_end - from + 1;

	const std::wstring wide_dest = ToWide(dest_path);
	HANDLE file = CreateFileW(wide_dest.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr,
		append ? OPEN_EXISTING : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
	if (file == INVALID_HANDLE_VALUE)
	{
		out_error = "Cannot write " + dest_path + " (error " + std::to_string(GetLastError()) + ")";
		CloseAll(request, connect, session);
		return false;
	}
	if (append)
		SetFilePointer(file, 0, nullptr, FILE_END);

	bool ok = true;
	std::vector<char> buffer(65536);
	for (;;)
	{
		if (cancel && cancel())
		{
			out_error = "Cancelled";
			ok = false;
			break;
		}

		if (remaining == 0)
			break; // the slice is complete

		DWORD available = 0;
		if (!WinHttpQueryDataAvailable(request, &available))
		{
			out_error = "Connection lost";
			ok = false;
			break;
		}
		if (available == 0)
			break; // end of body

		DWORD to_read = available < buffer.size() ? available : static_cast<DWORD>(buffer.size());
		if (remaining >= 0 && remaining < static_cast<long long>(to_read))
			to_read = static_cast<DWORD>(remaining);
		DWORD read = 0;
		if (!WinHttpReadData(request, buffer.data(), to_read, &read))
		{
			out_error = "Connection lost";
			ok = false;
			break;
		}
		if (read == 0)
			break;

		DWORD written = 0;
		if (!WriteFile(file, buffer.data(), read, &written, nullptr) || written != read)
		{
			out_error = "Disk write failed";
			ok = false;
			break;
		}
		if (remaining >= 0)
			remaining -= read;
		if (on_progress)
			on_progress(static_cast<long long>(read));
	}

	CloseHandle(file);
	CloseAll(request, connect, session);
	return ok;
}

} // namespace se
