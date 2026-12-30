#pragma once

#include <filesystem>

namespace Vkm::Platform {

/// A loaded shared library (.dll or .so), unloaded with the object; the copy it was loaded from, if any, is then deleted.
class DynamicLibrary {
    public:
        DynamicLibrary() = default;
        ~DynamicLibrary();

        DynamicLibrary(const DynamicLibrary& other) = delete;
        DynamicLibrary& operator=(const DynamicLibrary& other) = delete;

        DynamicLibrary(DynamicLibrary && other) = delete;
        DynamicLibrary& operator=(DynamicLibrary && other) = delete;

    public:
        /**
         * @brief Load the library at @p path, after unloading any loaded before.
         *
         * A library that it needs can lie beside it. On Windows it is found there or beside the program, or it is the system's own, but it is not looked for in PATH. On Linux it is found beside it when the library was linked with `$ORIGIN` as its search path.
         *
         * @return Whether it loaded; a failure is logged, with the name of a library that it needs and that is not there.
         */
        [[nodiscard]] bool load(const std::filesystem::path& path);

        /**
         * @brief Load a copy of the library at @p built, so that the original can be rebuilt while the program runs.
         *
         * Any library loaded before is unloaded first, and the copies of @p built that ended processes left beside it are deleted. Any file there with a copy's name is taken for a copy. unload() deletes the copy.
         *
         * In a folder that takes no new file, as an installed program's does not, the original is loaded in place. Any other failure to copy loads nothing. Both are logged, and so is a failed load.
         *
         * @param built The library file that the build wrote.
         * @return Whether a library is loaded, either the copy or the original.
         */
        [[nodiscard]] bool loadCopy(const std::filesystem::path& built);

        /// Unload the library, if one is loaded, and delete the copy it was loaded from.
        void unload();

        /// The address of the exported symbol @p name, or null when the symbol is missing or nothing is loaded.
        void* symbol(const char* name) const;

        /// Whether a library is loaded, either the original or its copy.
        bool isLoaded() const { return m_handle != nullptr; }

    private:
        void*                 m_handle = nullptr;
        std::filesystem::path m_copy;  ///< Empty for a library loaded in place.
};

} // namespace Vkm::Platform
