// The only file that includes the generated header, so a new commit recompiles just this file.
#include "version.h"
#include "version_info.h"

namespace wordspace {

const char *version() { return WORDSPACE_VERSION; }
const char *version_base() { return WORDSPACE_VERSION_BASE; }
const char *version_commit() { return WORDSPACE_COMMIT; }

} // namespace wordspace
