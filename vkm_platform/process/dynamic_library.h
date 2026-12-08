#pragma once

#include <filesystem>

namespace Vkm::Platform {

/// A loaded shared library (.dll, .so), unloaded with it, and the copy it was loaded from deleted.
class DynamicLibrary {
    public:
        DynamicLibrary() = default;
        ~DynamicLibrary();

        DynamicLibrary(const DynamicLibrary& other) = delete;
        DynamicLibrary& operator=(const DynamicLibrary& other) = delete;

        DynamicLibrary(DynamicLibrary && other) = delete;
        DynamicLibrary& operator=(DynamicLibrary && other) = delete;

    public:
        /// Load the library at @p path, unloading any loaded before it, and return whether it opened; a failure is logged.
        [[nodiscard]] bool load(const std::filesystem::path& path);

        /**
         * @brief Load a copy of the library at @p built, unloading any loaded before it, so the original can be rebuilt while the copy is loaded: Windows locks a loaded library against writes.
         *
         * The copies of @p built that processes now ended left beside it are deleted first, and any file beside it named as a copy is taken for one. A folder that takes no file, read-only as an installed program's, loads the original in place; any other failure to copy loads nothing. Either is logged, as is a loader's refusal. unload() deletes the copy.
         *
         * @param built The library as its build wrote it.
         * @return Whether a library is loaded, the copy or the original.
         */
        [[nodiscard]] bool loadCopy(const std::filesystem::path& built);

        /// Unload the library, if one is loaded, and delete the copy it was loaded from.
        void unload();

        /// The address of the exported symbol @p name, cast by the caller to its type; null when it is absent or nothing is loaded.
        void* symbol(const char* name) const;

        /// Whether a library is loaded, the original or its copy.
        bool isLoaded() const { return m_handle != nullptr; }

    private:
        void*                 m_handle = nullptr;
        std::filesystem::path m_copy;  ///< What loadCopy() loaded from; empty for a library loaded in place.
};

} // namespace Vkm::Platform
