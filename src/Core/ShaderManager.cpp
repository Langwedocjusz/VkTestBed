#include "ShaderManager.h"
#include "Pch.h"

#include "FileHandle.h"
#include "Path.h"

#include <efsw/efsw.hpp>

#include <algorithm>
#include <functional>
#include <regex>
#include <vector>

class UpdateListener : public efsw::FileWatchListener {
  public:
    UpdateListener([[maybe_unused]] std::function<void()> callback);

    void handleFileAction(
        efsw::WatchID      watchid,
        const std::string &dir,
        const std::string &filename,
        efsw::Action       action,
        std::string        oldFilename
    ) override;

  private:
    std::function<void()> mCallback;
};

ShaderManager::ShaderManager(VulkanContext &ctx, const std::string &sourceDir, const std::string &bytecodeDir)
    : mCtx(ctx)
{
    mSourceDir   = Path::Current() / Path(sourceDir);
    mBytecodeDir = Path::Current() / Path(bytecodeDir);

    // Setup directory watcher:
    mFileWatcher    = std::make_unique<efsw::FileWatcher>();
    mUpdateListener = std::make_unique<UpdateListener>([this]() { this->CheckForUpdates(); });

    mFileWatcher->addWatch(sourceDir, mUpdateListener.get(), true);
    mFileWatcher->watch();
}

// Defined here for pimpl:
ShaderManager::~ShaderManager() = default;

ShaderStageInfo ShaderManager::Get(const ShaderSource &source, VkShaderStageFlagBits stage)
{
    if (!mSourceInfos.contains(source))
    {
        mSourceInfos.try_emplace(
            source,
            BytecodeInfo{
                .Filepath   = GetDstPath(source),
                .Generation = 0,
                .Dirty      = false,
            }
        );
    }

    auto &byteInfo = mSourceInfos.at(source);
    auto &dstPath  = byteInfo.Filepath;

    if (!dstPath.Exists())
    {
        dstPath.Parent().CreateDirectories();
        CallCompiler(source, dstPath);
    }

    auto ret       = Shader::GetStageInfo(mCtx, dstPath.String(), stage);
    ret.Generation = byteInfo.Generation;

    return ret;
}

bool ShaderManager::CompilationScheduled()
{
    return mCompilationScheduled;
}

void ShaderManager::CheckForUpdates()
{
    for (auto &[source, byteCodeInfo] : mSourceInfos)
    {
        auto srcTime = GetSourceTime(source.Path);
        auto dstTime = byteCodeInfo.Filepath.LastWriteTime();

        if (srcTime > dstTime)
        {
            byteCodeInfo.Dirty    = true;
            mCompilationScheduled = true;
        }
    }
}

static std::vector<Path> GetImmediateIncludePaths(Path &path);

int64_t ShaderManager::GetSourceTime(const std::string &pathStr)
{
    auto path = mSourceDir / pathStr;

    int64_t time = path.LastWriteTime();

    std::vector<Path> processed{};
    std::vector<Path> queued{};

    queued.push_back(std::move(path));

    while (!queued.empty())
    {
        auto current = std::move(queued.back());
        queued.pop_back();

        time          = std::max(time, current.LastWriteTime());
        auto includes = GetImmediateIncludePaths(current);

        processed.push_back(std::move(current));

        for (auto &include : includes)
        {
            if (std::ranges::contains(processed, include))
            {
                continue;
            }

            queued.push_back(std::move(include));
        }
    }

    return time;
}

void ShaderManager::CompileBytecode()
{
    mCompilationScheduled = false;

    for (auto &[source, byteCodeInfo] : mSourceInfos)
    {
        if (!byteCodeInfo.Dirty)
        {
            continue;
        }

        CallCompiler(source, byteCodeInfo.Filepath);

        // Update info:
        byteCodeInfo.Dirty       = false;
        byteCodeInfo.Generation += 1;
    }
}

void ShaderManager::CallCompiler(const ShaderSource &src, const Path &dst)
{
    // TODO: Check if string encoding is ok for "system":
    auto srcPathStr = (mSourceDir / src.Path).String();
    auto dstPathStr = dst.String();

    // NOTE: -g appends source level debug info,
    // which can be consumed for example by nsight graphics:
    std::string cmd = "glslc --target-env=vulkan1.3 -g ";
    
    for (const auto &define : src.Defines)
    {
        cmd += "-D";
        cmd += define;
        cmd += " ";
    }

    cmd += srcPathStr;
    cmd += " -o "; 
    cmd += dstPathStr;

    // TODO: maybe figure out a nicer way to do this:
    system(cmd.c_str());
}

// === Helper definitions: ======================================

Path ShaderManager::GetDstPath(const ShaderSource &src)
{
    auto srcPath = mSourceDir / src.Path;

    auto parentPath    = srcPath.Parent();
    auto relParentPath = parentPath.Relative(mSourceDir);

    std::string filename = srcPath.Filename();
    
    for (const auto &define : src.Defines)
    {
        filename += define;
    }
    
    filename += ".spv";

    return mBytecodeDir / relParentPath / filename;
}

static bool ContainsIncludeDirective(const std::string &line)
{
    const std::regex incRegex("[[:blank:]]*#[[:blank:]]*include[[:blank:]]+\".*\"");
    return std::regex_match(line, incRegex);
}

static std::string GetFilename(const std::string &includeLine)
{
    const auto first = includeLine.find_first_of('\"');
    const auto last  = includeLine.find_last_of('\"');

    return includeLine.substr(first + 1, last - first - 1);
}

static std::vector<Path> GetImmediateIncludePaths(Path &path)
{
    std::vector<Path> res{};

    auto file = *FileHandle::TryOpen(path.String());

    std::string line;

    while (file.GetLine(line))
    {
        if (ContainsIncludeDirective(line))
        {
            auto includePath = path.Parent() / GetFilename(line);
            res.push_back(includePath);
        }
    }

    return res;
}

// === Update Listener implementation: ========================================

UpdateListener::UpdateListener([[maybe_unused]] std::function<void()> callback)
    : mCallback(std::move(callback))
{
}

void UpdateListener::handleFileAction(
    efsw::WatchID      watchid,
    const std::string &dir,
    const std::string &filename,
    efsw::Action       action,
    std::string        oldFilename
)
{
    (void)watchid;
    (void)dir;
    (void)filename;
    (void)action;
    (void)oldFilename;

    switch (action)
    {
        case efsw::Actions::Modified: {
            mCallback();
            break;
        }
        default: {
            break;
        }
    }
}