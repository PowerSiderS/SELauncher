/*
 * Sha256.h
 *
 * SHA-256 hashing through the Windows CNG API (bcrypt.lib). The update system
 * uses it to verify every downloaded file against the hash in the manifest and
 * to build a local cache so unchanged files are not re-hashed on every launch.
 */
#pragma once

#include <cstddef>
#include <string>

namespace se {

// Lowercase hex digest of a memory buffer.
std::string Sha256Hex(const void* data, std::size_t length);

// Lowercase hex digest of a file, streamed so large VPKs do not load into
// memory. Returns false if the file cannot be opened or hashed.
bool Sha256FileHex(const std::string& path, std::string& out_hex);

} // namespace se
