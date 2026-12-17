// Wordspace's version, baked in at build time (see cmake/version.cmake and VERSION).
#pragma once

namespace wordspace {

// Full version, e.g. "0.1.0" on a release tag or "0.1.0+5.gabc1234" five commits after it.
const char *version();
// The release number alone, e.g. "0.1.0".
const char *version_base();
// Full git commit hash the build was made from, or "unknown".
const char *version_commit();

} // namespace wordspace
