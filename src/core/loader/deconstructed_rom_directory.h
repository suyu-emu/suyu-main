// SPDX-FileCopyrightText: Copyright 2026 suyu Emulator Project
// SPDX-License-Identifier: GPL-3.0-or-later

// SPDX-FileCopyrightText: Copyright 2018 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include "common/common_types.h"
#include "core/file_sys/program_metadata.h"
#include "core/loader/loader.h"

namespace Core {
class System;
}

namespace Loader {

/**
 * Resolves the RomFS belonging to a loose ExeFS directory. Packed RomFS files take precedence;
 * otherwise, an extracted romfs directory is exposed as a lazy virtual image.
 */
FileSys::VirtualFile ResolveDeconstructedRomFS(const FileSys::VirtualDir& exefs_dir);

/**
 * This class loads a "deconstructed ROM directory", which are the typical format we see for Switch
 * game dumps. The path should be a "main" NSO, which must be in a directory that contains the other
 * standard ExeFS NSOs (e.g. rtld, sdk, etc.). It will automatically find and load these.
 * Furthermore, it will use a romfs.bin/romfs file beside the NSOs or ExeFS, or build a virtual
 * RomFS from an extracted romfs directory beside ExeFS.
 */
class AppLoader_DeconstructedRomDirectory final : public AppLoader {
public:
    explicit AppLoader_DeconstructedRomDirectory(FileSys::VirtualFile main_file, bool override_update_ = false);
    // An ExeFS directory must contain 'main' and 'main.npdm'.
    explicit AppLoader_DeconstructedRomDirectory(
        FileSys::VirtualDir directory, bool override_update_ = false,
        FileSys::VirtualFile romfs_ = {},
        std::vector<std::pair<u64, FileSys::VirtualFile>> baked_aoc_ = {},
        FileSys::VirtualFile base_npdm_ = {});

    /**
     * Identifies whether or not the given file is a deconstructed ROM directory.
     *
     * @param dir_file The file to verify.
     *
     * @return FileType::DeconstructedRomDirectory, or FileType::Error
     *         if the file is not a deconstructed ROM directory.
     */
    static FileType IdentifyType(const FileSys::VirtualFile& dir_file);

    FileType GetFileType() const override {
        return IdentifyType(file);
    }

    LoadResult Load(Kernel::KProcess& process, Core::System& system) override;

    ResultStatus ReadRomFS(FileSys::VirtualFile& out_dir) override;
    ResultStatus ReadIcon(std::vector<u8>& out_buffer) override;
    ResultStatus ReadProgramId(u64& out_program_id) override;
    ResultStatus ReadTitle(std::string& title) override;
    bool IsRomFSUpdatable() const override;

    ResultStatus ReadNSOModules(Modules& out_modules) override;

private:
    FileSys::ProgramMetadata metadata;
    FileSys::VirtualFile romfs;
    FileSys::VirtualDir dir;
    FileSys::VirtualFile base_npdm;
    std::vector<std::pair<u64, FileSys::VirtualFile>> baked_aoc;

    std::vector<u8> icon_data;
    std::string name;
    u64 title_id{};
    bool override_update;

    Modules modules;
};

} // namespace Loader
