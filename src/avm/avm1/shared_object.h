#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

#include "core/atom.h"

namespace reflash::avm1 {

/// Root directory holding persistent shared objects.
///
/// `$XDG_DATA_HOME/reflash/sharedobjects`, falling back to
/// `~/.local/share/reflash/sharedobjects`. Tests call
/// setSharedObjectRootOverride() to redirect everything into a temp directory.
std::filesystem::path sharedObjectRoot();

/// Replaces the storage root (empty resets to the default).
void setSharedObjectRootOverride(std::optional<std::filesystem::path> root);

/// Stable hex digest of a movie identity (absolute path or URL), used to keep
/// each movie's shared objects apart.
std::string movieIdentityHash(std::string_view identity);

/// Directory holding the shared objects of one movie.
std::filesystem::path sharedObjectDirectory(std::string_view movie_hash);

/// Path of one shared object file (`<root>/<hash>/<name>.json`).
std::filesystem::path sharedObjectPath(std::string_view movie_hash, std::string_view name);

/// Serializes a value as JSON. Objects keep their enumerable properties,
/// arrays their elements; undefined, functions and other exotic values are
/// written as `null` so a saved object always reloads as plain data.
std::string serializeSharedObject(Atom value);

/// Parses JSON back into objects/arrays/primitives; undefined when malformed.
Atom deserializeSharedObject(std::string_view json);

/// Loads `<root>/<hash>/<name>.json`; undefined when missing or malformed.
Atom loadSharedObjectFile(std::string_view movie_hash, std::string_view name);

/// Writes the file atomically (temporary file in the same directory, then
/// rename). Returns false when the directory or file cannot be written.
bool saveSharedObjectFile(std::string_view movie_hash, std::string_view name, Atom data);

/// Removes the file; a missing file is not an error.
bool removeSharedObjectFile(std::string_view movie_hash, std::string_view name);

}  // namespace reflash::avm1
