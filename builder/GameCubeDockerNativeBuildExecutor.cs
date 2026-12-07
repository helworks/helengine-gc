using System.Diagnostics;

namespace helengine.gamecube.builder;

/// <summary>
/// Invokes the Dockerized GameCube native build with packaged-disc boot mode enabled.
/// </summary>
public sealed class GameCubeDockerNativeBuildExecutor : IGameCubeNativeBuildExecutor {
    /// <summary>
    /// Builds the packaged-mode native DOL and stages it into the builder workspace.
    /// </summary>
    /// <param name="paths">Workspace paths that define the packaged build inputs and outputs.</param>
    /// <param name="cancellationToken">Cancellation token that can stop the native build cooperatively.</param>
    public void Build(GameCubeBuilderPaths paths, CancellationToken cancellationToken) {
        if (paths == null) {
            throw new ArgumentNullException(nameof(paths));
        }
        // Validate the explicit opt-in and immutable image before filesystem/process sideeffects.
        IReadOnlyList<string> benchmarkArguments = GameCubeBenchmarkNativeSettings.ReadArguments();
        bool benchmark = benchmarkArguments.Count != 0;
        string benchmarkImage = GameCubeBenchmarkNativeSettings.ReadSdkImage(benchmark);
        if (benchmark && (!paths.SystemReportEnabled || !paths.GeneratedRuntimeModuleRegistrationEnabled
            || paths.MemoryCardDiagnosticJournalEnabled || paths.NintendontHandoffDiagnosticEnabled
            || paths.FirstFrameTraceDiagnosticEnabled || paths.ExceptionScreenDiagnosticEnabled
            || paths.DirectFrameDiagnosticEnabled || paths.LogoAnimationDiagnosticEnabled || paths.InputTraceDiagnosticEnabled)) {
            throw new InvalidOperationException("GameCube benchmark requires UART and generated modules enabled, all existing diagnostic overlays/I/O disabled.");
        }
        Directory.CreateDirectory(paths.NativeObjectCacheRootPath);
        if (benchmark) {
            File.WriteAllText(Path.Combine(paths.NativeObjectCacheRootPath, "helengine_gamecube_benchmark.hpp"),
                GameCubeBenchmarkNativeSettings.CreateHeader(benchmarkArguments), new System.Text.UTF8Encoding(false));
        }

        ProcessStartInfo startInfo = CreateStartInfo(paths);
        GameCubeBenchmarkNativeSettings.ApplyArguments(startInfo, benchmarkArguments, benchmarkImage);

        GameCubeProcessRunResult result = new GameCubeProcessOutputStreamer().Run(startInfo, cancellationToken);

        if (result.ExitCode != 0) {
            throw new InvalidOperationException(
                "GameCube native packaged-disc build failed."
                + Environment.NewLine
                + result.StandardOutput
                + Environment.NewLine
                + result.StandardError);
        }

        string builtDolPath = Path.Combine(paths.NativeObjectCacheRootPath, "helengine_gc.dol");
        if (!File.Exists(builtDolPath)) {
            throw new FileNotFoundException("The packaged native GameCube DOL was not produced by the Docker build.", builtDolPath);
        }

        string nativeExecutableDirectoryPath = Path.GetDirectoryName(paths.NativeExecutablePath) ?? throw new InvalidOperationException("Native executable directory path could not be resolved.");
        Directory.CreateDirectory(nativeExecutableDirectoryPath);
        File.Copy(builtDolPath, paths.NativeExecutablePath, true);

        string builtApploaderPath = Path.Combine(paths.NativeObjectCacheRootPath, "packaged-disc", "apploader.img");
        if (!File.Exists(builtApploaderPath)) {
            throw new FileNotFoundException("The packaged native GameCube apploader image was not produced by the Docker build.", builtApploaderPath);
        }

        string nativeApploaderDirectoryPath = Path.GetDirectoryName(paths.NativeApploaderImagePath) ?? throw new InvalidOperationException("Native apploader directory path could not be resolved.");
        Directory.CreateDirectory(nativeApploaderDirectoryPath);
        File.Copy(builtApploaderPath, paths.NativeApploaderImagePath, true);

        string builtGenericBootImagePath = Path.Combine(paths.NativeObjectCacheRootPath, "packaged-disc", "gbi.hdr");
        if (!File.Exists(builtGenericBootImagePath)) {
            throw new FileNotFoundException("The packaged native GameCube generic boot image header was not produced by the Docker build.", builtGenericBootImagePath);
        }

        string nativeGenericBootImageDirectoryPath = Path.GetDirectoryName(paths.NativeGenericBootImagePath) ?? throw new InvalidOperationException("Native generic boot image directory path could not be resolved.");
        Directory.CreateDirectory(nativeGenericBootImageDirectoryPath);
        File.Copy(builtGenericBootImagePath, paths.NativeGenericBootImagePath, true);
    }

    /// <summary>
    /// Creates the Docker process start info for one packaged native GameCube build.
    /// </summary>
    /// <param name="paths">Workspace paths that define the packaged build inputs and outputs.</param>
    /// <returns>Configured Docker process start info.</returns>
    static ProcessStartInfo CreateStartInfo(GameCubeBuilderPaths paths) {
        if (paths == null) {
            throw new ArgumentNullException(nameof(paths));
        }

        ProcessStartInfo startInfo = new() {
            FileName = "docker",
            WorkingDirectory = paths.RepositoryRootPath,
            UseShellExecute = false,
            CreateNoWindow = true,
            RedirectStandardOutput = true,
            RedirectStandardError = true
        };

        string generatedCoreContainerPath = "/workspace/" + paths.GeneratedCoreRelativePath;
        startInfo.ArgumentList.Add("run");
        startInfo.ArgumentList.Add("--platform");
        startInfo.ArgumentList.Add("linux/amd64");
        startInfo.ArgumentList.Add("--rm");
        startInfo.ArgumentList.Add("-v");
        startInfo.ArgumentList.Add(paths.RepositoryRootPath + ":/workspace");
        startInfo.ArgumentList.Add("-v");
        startInfo.ArgumentList.Add(paths.NativeObjectCacheRootPath + ":/native-build");
        if (!IsPathUnderRoot(paths.GeneratedCoreRootPath, paths.RepositoryRootPath)) {
            generatedCoreContainerPath = "/helengine-generated-core";
            startInfo.ArgumentList.Add("-v");
            startInfo.ArgumentList.Add(paths.GeneratedCoreRootPath + ":" + generatedCoreContainerPath);
        }

        startInfo.ArgumentList.Add("-w");
        startInfo.ArgumentList.Add("/workspace");
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add("HELENGINE_CORE_CPP_ROOT=" + generatedCoreContainerPath);
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add("HELENGINE_GAMECUBE_BOOT_MODE=packaged-disc");
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add(
            "HELENGINE_GAMECUBE_MEMORY_CARD_DIAGNOSTIC_JOURNAL="
            + (paths.MemoryCardDiagnosticJournalEnabled ? "1" : "0"));
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add(
            "HELENGINE_GAMECUBE_NINTENDONT_HANDOFF_DIAGNOSTIC="
            + (paths.NintendontHandoffDiagnosticEnabled ? "1" : "0"));
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add(
            "HELENGINE_GAMECUBE_FIRST_FRAME_TRACE_DIAGNOSTIC="
            + (paths.FirstFrameTraceDiagnosticEnabled ? "1" : "0"));
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add(
            "HELENGINE_GAMECUBE_EXCEPTION_SCREEN_DIAGNOSTIC="
            + (paths.ExceptionScreenDiagnosticEnabled ? "1" : "0"));
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add(
            "HELENGINE_GAMECUBE_GENERATED_RUNTIME_MODULE_REGISTRATION_ENABLED="
            + (paths.GeneratedRuntimeModuleRegistrationEnabled ? "1" : "0"));
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add(
            "HELENGINE_GAMECUBE_SYSTEM_REPORT_ENABLED="
            + (paths.SystemReportEnabled ? "1" : "0"));
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add(
            "HELENGINE_GAMECUBE_DIRECT_FRAME_DIAGNOSTIC="
            + (paths.DirectFrameDiagnosticEnabled ? "1" : "0"));
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add(
            "HELENGINE_GAMECUBE_LOGO_ANIMATION_DIAGNOSTIC="
            + (paths.LogoAnimationDiagnosticEnabled ? "1" : "0"));
        startInfo.ArgumentList.Add("-e");
        startInfo.ArgumentList.Add(
            "HELENGINE_GAMECUBE_INPUT_TRACE_DIAGNOSTIC="
            + (paths.InputTraceDiagnosticEnabled ? "1" : "0"));
        startInfo.ArgumentList.Add("helengine-gc");
        startInfo.ArgumentList.Add("make");
        startInfo.ArgumentList.Add("all");
        startInfo.ArgumentList.Add("packaged-disc-assets");
        startInfo.ArgumentList.Add("BUILD_DIR=/native-build");
        return startInfo;
    }

    /// <summary>
    /// Returns true when one filesystem path is inside the supplied root path.
    /// </summary>
    /// <param name="candidatePath">Candidate filesystem path.</param>
    /// <param name="rootPath">Containing filesystem root path.</param>
    /// <returns>True when the candidate path is inside the supplied root path.</returns>
    static bool IsPathUnderRoot(string candidatePath, string rootPath) {
        if (string.IsNullOrWhiteSpace(candidatePath)) {
            throw new ArgumentException("Candidate path is required.", nameof(candidatePath));
        }
        if (string.IsNullOrWhiteSpace(rootPath)) {
            throw new ArgumentException("Root path is required.", nameof(rootPath));
        }

        string fullCandidatePath = Path.GetFullPath(candidatePath);
        string fullRootPath = Path.GetFullPath(rootPath);
        string relativePath = Path.GetRelativePath(fullRootPath, fullCandidatePath);
        return !relativePath.StartsWith("..", StringComparison.Ordinal) && !Path.IsPathRooted(relativePath);
    }
}
