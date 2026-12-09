#include <numkit/core/engine.hpp>
#include <numkit/pkg.hpp>

namespace numkit::pkg::detail {
namespace {

struct PkgStandardHookRegistrar {
    PkgStandardHookRegistrar()
    {
        Engine::registerStandardLibraryHook(&numkit::pkg::install);
    }
};

const PkgStandardHookRegistrar gPkgStandardHookRegistrar{};

} // namespace
} // namespace numkit::pkg::detail
