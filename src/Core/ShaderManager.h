#pragma once

#include "Path.h"
#include "Shader.h"

#include <map>
#include <set>
#include <memory>

namespace efsw
{
class FileWatcher;
}

class UpdateListener;

struct ShaderSource {
    std::string           Path;
    std::set<std::string> Defines;
    
    auto operator<=>(const ShaderSource &) const = default;
};

struct BytecodeInfo {
    Path    Filepath;
    int32_t Generation;
    bool    Dirty;
};

class ShaderManager {
  public:
    ShaderManager(VulkanContext &ctx, const std::string &sourceDir, const std::string &bytecodeDir);
    ~ShaderManager();

    ShaderStageInfo Get(const ShaderSource &source, VkShaderStageFlagBits stage);

    bool CompilationScheduled();
    void CompileBytecode();

  private:
    void    CheckForUpdates();
    void    CallCompiler(const ShaderSource &src, const Path &dst);
    int64_t GetSourceTime(const std::string &path);

    Path GetDstPath(const ShaderSource &src);

  private:
    VulkanContext &mCtx;

    Path mSourceDir;
    Path mBytecodeDir;

    std::map<ShaderSource, BytecodeInfo> mSourceInfos;

    bool mCompilationScheduled = false;

    std::unique_ptr<efsw::FileWatcher> mFileWatcher;
    std::unique_ptr<UpdateListener>    mUpdateListener;
};