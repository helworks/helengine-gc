using System.Diagnostics;
using System.Globalization;
using System.Text.Json;
using System.Text.RegularExpressions;

namespace helengine.gamecube.builder;

/// <summary>
/// Validates one explicit private benchmark request before any value reaches Make or its shell.
/// </summary>
internal static class GameCubeBenchmarkNativeSettings {
    /// <summary>Limits this small build request independently of unreliable placeholder file-size metadata.</summary>
    const int MaximumConfigBytes = 65536;

    /// <summary>
    /// Returns no extra arguments for ordinary builds, or validated benchmark arguments for an explicit request.
    /// </summary>
    /// <returns>Ordered wrapper arguments; the generated numeric and profiler policies remain authoritative.</returns>
    public static IReadOnlyList<string> ReadArguments() {
        string path = Environment.GetEnvironmentVariable("HELENGINE_GAMECUBE_BENCHMARK_CONFIG");
        if (string.IsNullOrEmpty(path)) {
            return [];
        }

        JsonDocument document;
        try {
            using FileStream stream = File.OpenRead(path);
            byte[] bytes = new byte[MaximumConfigBytes + 1];
            int count = 0;
            while (count < bytes.Length) {
                int read = stream.Read(bytes, count, bytes.Length - count);
                if (read == 0) { break; }
                count += read;
            }
            if (count > MaximumConfigBytes) {
                throw new InvalidOperationException("GameCube benchmark configuration exceeds its byte limit.");
            }
            int prefix = count >= 3 && bytes[0] == 239 && bytes[1] == 187 && bytes[2] == 191 ? 3 : 0;
            document = JsonDocument.Parse(new ReadOnlyMemory<byte>(bytes, prefix, count - prefix));
        } catch (Exception exception) when (exception is JsonException || exception is IOException || exception is UnauthorizedAccessException) {
            throw new InvalidOperationException("Cannot read the explicit GameCube benchmark configuration.", exception);
        }

        using (document) {
            JsonElement root = document.RootElement;
            if (root.ValueKind != JsonValueKind.Object) {
                throw new InvalidOperationException("GameCube benchmark configuration must be an object.");
            }
            HashSet<string> names = new HashSet<string>(StringComparer.Ordinal);
            foreach (JsonProperty property in root.EnumerateObject()) {
                if (!names.Add(property.Name)) {
                    throw new InvalidOperationException("Duplicate GameCube benchmark property: " + property.Name);
                }
            }

            string[] expectedNames = ["mode", "scene", "scene_guid", "capture_id", "warmup_app_frames", "requested_app_frames", "iteration"];
            if (names.Count != expectedNames.Length || expectedNames.Any(name => !names.Contains(name))) {
                throw new InvalidOperationException("GameCube benchmark configuration requires exactly seven known properties.");
            }
            string mode = GetToken(root, "mode");
            if (mode != "baseline" && mode != "trace") {
                throw new InvalidOperationException("GameCube benchmark mode must be baseline or trace.");
            }
            string scene = GetToken(root, "scene");
            string sceneId = GetToken(root, "scene_guid");
            string captureId = GetToken(root, "capture_id");
            uint warmup = GetUInt32(root, "warmup_app_frames");
            uint frames = GetUInt32(root, "requested_app_frames");
            uint iteration = GetUInt32(root, "iteration");
            if (warmup > 30u) {
                throw new InvalidOperationException("GameCube benchmark warmup exceeds the bounded request.");
            }
            if (frames == 0 || frames > (mode == "baseline" ? 30u : 3u)) {
                throw new InvalidOperationException("GameCube benchmark frame request exceeds its fixed storage.");
            }

            return [
                "-BenchmarkMode", mode,
                "-BenchmarkScene", scene,
                "-BenchmarkSceneId", sceneId,
                "-BenchmarkCaptureId", captureId,
                "-BenchmarkWarmupFrames", warmup.ToString(CultureInfo.InvariantCulture),
                "-BenchmarkFrames", frames.ToString(CultureInfo.InvariantCulture),
                "-BenchmarkIteration", iteration.ToString(CultureInfo.InvariantCulture)
            ];
        }
    }

    /// <summary>Requires an immutable locally available SDK image for explicit benchmark builds.</summary>
    /// <param name="required">Whether benchmark configuration was supplied.</param>
    /// <returns>The exact immutable image identity, or an empty string for ordinary builds.</returns>
    public static string ReadSdkImage(bool required) {
        if (!required) {
            return string.Empty;
        }
        string image = Environment.GetEnvironmentVariable("HELENGINE_GAMECUBE_BENCHMARK_SDK_IMAGE");
        if (image == null || !Regex.IsMatch(image, "\\Asha256:[0-9a-f]{64}\\z", RegexOptions.CultureInvariant)) {
            throw new InvalidOperationException("HELENGINE_GAMECUBE_BENCHMARK_SDK_IMAGE must be an immutable lowercase sha256 image identity.");
        }
        return image;
    }

    /// <summary>Reads an ASCII token that is safe in the existing Make and CMake command flow.</summary>
    /// <param name="root">Configuration object.</param>
    /// <param name="name">Required property name.</param>
    /// <returns>The validated token.</returns>
    static string GetToken(JsonElement root, string name) {
        if (!root.TryGetProperty(name, out JsonElement value) || value.ValueKind != JsonValueKind.String) {
            throw new InvalidOperationException("Missing GameCube benchmark token: " + name);
        }
        string token = value.GetString();
        if (token == null || !Regex.IsMatch(token, "\\A[A-Za-z0-9_.-]{1,80}\\z", RegexOptions.CultureInvariant)) {
            throw new InvalidOperationException("Invalid GameCube benchmark token: " + name);
        }
        return token;
    }

    /// <summary>Reads an exact unsigned configuration integer without accepting floating point values.</summary>
    /// <param name="root">Configuration object.</param>
    /// <param name="name">Required property name.</param>
    /// <returns>The validated unsigned integer.</returns>
    static uint GetUInt32(JsonElement root, string name) {
        if (!root.TryGetProperty(name, out JsonElement value) || value.ValueKind != JsonValueKind.Number || !value.TryGetUInt32(out uint result)) {
            throw new InvalidOperationException("Invalid GameCube benchmark uint32: " + name);
        }
        return result;
    }
    /// <summary>Emits only validated token/integer defines, outside the native build directory's source tree.</summary>
    /// <param name="arguments">Ordered values returned by ReadArguments.</param>
    /// <returns>ASCII benchmark header; no source or generated core rewrite.</returns>
    public static string CreateHeader(IReadOnlyList<string> arguments) {
        if (arguments.Count != 14) { throw new InvalidOperationException("Incomplete benchmark arguments."); }
        string mode = arguments[1];
        if (mode != "baseline" && mode != "trace") { throw new InvalidOperationException("Invalid benchmark mode."); }
        return "#pragma once\n"
            + "#define HELENGINE_GAMECUBE_BENCHMARK_BASELINE " + (mode == "baseline" ? "1" : "0") + "\n"
            + "#define HELENGINE_GAMECUBE_BENCHMARK_TRACE " + (mode == "trace" ? "1" : "0") + "\n"
            + "#define GC_BENCH_SCENE \"" + arguments[3] + "\"\n"
            + "#define GC_BENCH_SCENE_GUID \"" + arguments[5] + "\"\n"
            + "#define GC_BENCH_CAPTURE_ID \"" + arguments[7] + "\"\n"
            + "#define GC_BENCH_WARMUP_FRAMES " + arguments[9] + "u\n"
            + "#define GC_BENCH_MEASURED_FRAMES " + arguments[11] + "u\n"
            + "#define GC_BENCH_ITERATION " + arguments[13] + "u\n";
    }

    /// <summary>Changes only explicit benchmark invocations; ordinary arguments are left byte-for-byte intact.</summary>
    /// <param name="startInfo">Existing native invocation, never executed by this method.</param>
    /// <param name="arguments">Strict benchmark configuration values.</param>
    /// <param name="image">Validated immutable image identity.</param>
    public static void ApplyArguments(ProcessStartInfo startInfo, IReadOnlyList<string> arguments, string image) {
        if (arguments.Count == 0) { return; }
        int imageIndex = startInfo.ArgumentList.IndexOf("helengine-gc");
        if (imageIndex < 0) { throw new InvalidOperationException("Native image argument not found."); }
        startInfo.ArgumentList[imageIndex] = image;
        startInfo.ArgumentList.Insert(imageIndex, "HELENGINE_GAMECUBE_BENCHMARK_CONFIG_HEADER=/native-build/helengine_gamecube_benchmark.hpp");
        startInfo.ArgumentList.Insert(imageIndex, "-e");
        startInfo.ArgumentList.Insert(imageIndex, "HELENGINE_GAMECUBE_BENCHMARK_MODE=" + arguments[1]);
        startInfo.ArgumentList.Insert(imageIndex, "-e");
        startInfo.ArgumentList.Insert(1, "--pull=never");
    }

}
