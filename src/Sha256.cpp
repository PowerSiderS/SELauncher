/*
 * Sha256.cpp - CNG (bcrypt) implementation of the hashing in Sha256.h.
 */
#include "Sha256.h"

#include <windows.h>
#include <bcrypt.h>

#include <vector>

#include "Platform.h"

#pragma comment(lib, "bcrypt.lib")

namespace se {

namespace {

constexpr std::size_t kHashBytes = 32; // SHA-256 digest size

std::string ToHex(const unsigned char* bytes, std::size_t count)
{
	static const char* kDigits = "0123456789abcdef";
	std::string out;
	out.reserve(count * 2);
	for (std::size_t i = 0; i < count; ++i)
	{
		out.push_back(kDigits[bytes[i] >> 4]);
		out.push_back(kDigits[bytes[i] & 0x0F]);
	}
	return out;
}

// Small RAII wrapper so the algorithm provider is always released.
class Sha256Hasher {
public:
	Sha256Hasher()
	{
		if (BCryptOpenAlgorithmProvider(&algorithm_, BCRYPT_SHA256_ALGORITHM, nullptr, 0) < 0)
		{
			algorithm_ = nullptr;
			return;
		}
		DWORD object_size = 0;
		DWORD written = 0;
		if (BCryptGetProperty(algorithm_, BCRYPT_OBJECT_LENGTH,
				reinterpret_cast<PUCHAR>(&object_size), sizeof(object_size), &written, 0) < 0)
		{
			BCryptCloseAlgorithmProvider(algorithm_, 0);
			algorithm_ = nullptr;
			return;
		}
		object_.resize(object_size);
		if (BCryptCreateHash(algorithm_, &hash_, object_.data(),
				static_cast<ULONG>(object_.size()), nullptr, 0, 0) < 0)
		{
			hash_ = nullptr;
			BCryptCloseAlgorithmProvider(algorithm_, 0);
			algorithm_ = nullptr;
		}
	}

	~Sha256Hasher()
	{
		if (hash_)
			BCryptDestroyHash(hash_);
		if (algorithm_)
			BCryptCloseAlgorithmProvider(algorithm_, 0);
	}

	bool Valid() const { return hash_ != nullptr; }

	bool Update(const void* data, std::size_t length)
	{
		if (!hash_ || length == 0)
			return hash_ != nullptr;
		return BCryptHashData(hash_, static_cast<PUCHAR>(const_cast<void*>(data)),
			static_cast<ULONG>(length), 0) >= 0;
	}

	bool Finish(std::string& out_hex)
	{
		if (!hash_)
			return false;
		unsigned char digest[kHashBytes] = {};
		if (BCryptFinishHash(hash_, digest, kHashBytes, 0) < 0)
			return false;
		out_hex = ToHex(digest, kHashBytes);
		return true;
	}

private:
	BCRYPT_ALG_HANDLE algorithm_ = nullptr;
	BCRYPT_HASH_HANDLE hash_ = nullptr;
	std::vector<unsigned char> object_;
};

} // namespace

std::string Sha256Hex(const void* data, std::size_t length)
{
	Sha256Hasher hasher;
	if (!hasher.Valid() || !hasher.Update(data, length))
		return std::string();
	std::string hex;
	if (!hasher.Finish(hex))
		return std::string();
	return hex;
}

bool Sha256FileHex(const std::string& path, std::string& out_hex)
{
	const std::wstring wide = ToWide(path);
	HANDLE file = CreateFileW(wide.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
		OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
	if (file == INVALID_HANDLE_VALUE)
		return false;

	Sha256Hasher hasher;
	if (!hasher.Valid())
	{
		CloseHandle(file);
		return false;
	}

	std::vector<unsigned char> buffer(256 * 1024);
	bool ok = true;
	for (;;)
	{
		DWORD read = 0;
		if (!ReadFile(file, buffer.data(), static_cast<DWORD>(buffer.size()), &read, nullptr))
		{
			ok = false;
			break;
		}
		if (read == 0)
			break;
		if (!hasher.Update(buffer.data(), read))
		{
			ok = false;
			break;
		}
	}
	CloseHandle(file);

	if (!ok)
		return false;
	return hasher.Finish(out_hex);
}

} // namespace se
