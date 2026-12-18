using System.Diagnostics;

namespace NifeEngine;

internal static class Program
{
    private const int ExitOk = 0;
    private const int ExitUsage = 1;
    private const int ExitPlugin = 2;
    private const int ExitSimulation = 3;
    private const int ExitPlatform = 4;

    private static readonly float[] TimeScales = { 0.125f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f };

    public static int Main(string[] args)
    {
        string? pluginPath = null;
        bool test = false;

        for (int i = 0; i < args.Length; i++)
        {
            string argument = args[i];
            if (argument == "--test")
            {
                test = true;
            }
            else if (argument == "--plugin")
            {
                if (i + 1 >= args.Length)
                {
                    return UsageError("missing path after --plugin");
                }
                pluginPath = args[++i];
            }
            else if (argument.StartsWith("--plugin=", StringComparison.Ordinal))
            {
                pluginPath = argument["--plugin=".Length..];
                if (pluginPath.Length == 0)
                {
                    return UsageError("missing path after --plugin=");
                }
            }
            else if (argument is "--help" or "-h")
            {
                PrintUsage();
                return ExitOk;
            }
            else
            {
                return UsageError($"unknown argument '{argument}'");
            }
        }

        pluginPath ??= OperatingSystem.IsWindows() ? "gameplay.dll" : "libgameplay.so";
        string resolvedPath = ResolvePluginPath(pluginPath);

        try
        {
            GameplayPlugin plugin = GameplayPlugin.Load(resolvedPath);
            return test ? RunTest(plugin) : RunInteractive(plugin);
        }
        catch (PluginException ex)
        {
            Console.Error.WriteLine($"NifeEngine: error: {ex.Message}");
            return ExitPlugin;
        }
        catch (SimulationException ex)
        {
            Console.Error.WriteLine($"NifeEngine: error: {ex.Message}");
            return ExitSimulation;
        }
        catch (PlatformException ex)
        {
            Console.Error.WriteLine($"NifeEngine: error: {ex.Message}");
            return ExitPlatform;
        }
    }

    private static int RunTest(GameplayPlugin plugin)
    {
        int count = Simulation.Verify(plugin);
        Console.WriteLine(
            $"NifeEngine: loaded plugin with {count} entities; verified {Simulation.TestFrames} simulated frames");
        return ExitOk;
    }

    private static int RunInteractive(GameplayPlugin plugin)
    {
        int count = Simulation.ReadEntityCount(plugin);
        IntPtr window = IntPtr.Zero;
        IntPtr context = IntPtr.Zero;
        bool initialized = false;
        try
        {
            try
            {
                Native.Initialize();
            }
            catch (Exception ex) when (ex is DllNotFoundException or BadImageFormatException or TypeInitializationException)
            {
                throw new PlatformException($"could not load SDL2 or OpenGL: {ex.Message}", ex);
            }

            if (Native.SDL_Init(Sdl.InitVideo) != 0)
            {
                throw new PlatformException($"SDL_Init failed: {Native.GetSdlError()}");
            }
            initialized = true;

            SetGlAttribute(Sdl.GLContextMajorVersion, 2);
            SetGlAttribute(Sdl.GLContextMinorVersion, 1);
            SetGlAttribute(Sdl.GLContextProfileMask, Sdl.GLContextProfileCompatibility);
            SetGlAttribute(Sdl.GLDoubleBuffer, 1);
            SetGlAttribute(Sdl.GLDepthSize, 24);

            window = Native.SDL_CreateWindow(
                "NifeEngine",
                Sdl.WindowPosCentered,
                Sdl.WindowPosCentered,
                Renderer.Width,
                Renderer.Height,
                Sdl.WindowOpenGl | Sdl.WindowShown);
            if (window == IntPtr.Zero)
            {
                throw new PlatformException($"SDL_CreateWindow failed: {Native.GetSdlError()}");
            }

            context = Native.SDL_GL_CreateContext(window);
            if (context == IntPtr.Zero)
            {
                throw new PlatformException($"SDL_GL_CreateContext failed: {Native.GetSdlError()}");
            }

            Native.SDL_GL_SetSwapInterval(1);
            Renderer.Initialize();
            RunLoop(plugin, count, window);
            return ExitOk;
        }
        catch (Exception ex) when (ex is DllNotFoundException or BadImageFormatException or EntryPointNotFoundException or TypeInitializationException)
        {
            throw new PlatformException($"could not load SDL2 or OpenGL: {ex.Message}", ex);
        }
        finally
        {
            if (context != IntPtr.Zero)
            {
                Native.SDL_GL_DeleteContext(context);
            }
            if (window != IntPtr.Zero)
            {
                Native.SDL_DestroyWindow(window);
            }
            if (initialized)
            {
                Native.SDL_Quit();
            }
        }
    }

    private static void RunLoop(GameplayPlugin plugin, int count, IntPtr window)
    {
        const int initialScale = 3;
        bool paused = false;
        int scaleIndex = initialScale;
        float simulationTime = 0.0f;
        UpdateTitle(window, count, paused, TimeScales[scaleIndex]);

        Stopwatch clock = Stopwatch.StartNew();
        double previous = 0.0;
        bool running = true;

        while (running)
        {
            double frameStart = clock.Elapsed.TotalSeconds;
            double delta = frameStart - previous;
            previous = frameStart;
            if (delta > 0.1)
            {
                delta = 0.1;
            }
            if (delta < 0.0)
            {
                delta = 0.0;
            }

            SdlEvent ev = default;
            while (Native.SDL_PollEvent(ref ev) != 0)
            {
                if (ev.Type == Sdl.Quit)
                {
                    running = false;
                    break;
                }
                if (ev.Type != Sdl.KeyDown || ev.KeyState == 0 || ev.KeyRepeat != 0)
                {
                    continue;
                }
                if (ev.KeySym == Sdl.KeyEscape)
                {
                    running = false;
                    break;
                }
                if (ev.KeySym == Sdl.KeySpace)
                {
                    paused = !paused;
                    UpdateTitle(window, count, paused, TimeScales[scaleIndex]);
                }
                else if (ev.KeySym == Sdl.KeyLeft && scaleIndex > 0)
                {
                    scaleIndex--;
                    UpdateTitle(window, count, paused, TimeScales[scaleIndex]);
                }
                else if (ev.KeySym == Sdl.KeyRight && scaleIndex < TimeScales.Length - 1)
                {
                    scaleIndex++;
                    UpdateTitle(window, count, paused, TimeScales[scaleIndex]);
                }
            }
            if (!running)
            {
                break;
            }

            if (!paused)
            {
                simulationTime += (float)(delta * TimeScales[scaleIndex]);
            }

            Renderer.DrawFrame(plugin, count, simulationTime);
            Native.SDL_GL_SwapWindow(window);

            double elapsedMilliseconds = (clock.Elapsed.TotalSeconds - frameStart) * 1000.0;
            if (elapsedMilliseconds < 16.0)
            {
                uint delay = (uint)Math.Floor(16.0 - elapsedMilliseconds);
                if (delay > 0)
                {
                    Native.SDL_Delay(delay);
                }
            }
        }
    }

    private static void SetGlAttribute(int attribute, int value)
    {
        if (Native.SDL_GL_SetAttribute((uint)attribute, value) != 0)
        {
            throw new PlatformException($"SDL_GL_SetAttribute({attribute}) failed: {Native.GetSdlError()}");
        }
    }

    private static void UpdateTitle(IntPtr window, int count, bool paused, float timeScale)
    {
        string state = paused ? " | PAUSED" : "";
        string title = FormattableString.Invariant(
            $"NifeEngine | {count} entities | Space: pause  Left/Right: time x{timeScale:0.###}{state}");
        Native.SDL_SetWindowTitle(window, title);
    }

    private static string ResolvePluginPath(string path)
    {
        if (File.Exists(path))
        {
            return Path.GetFullPath(path);
        }
        if (Path.IsPathRooted(path) ||
            path.Contains(Path.DirectorySeparatorChar) ||
            path.Contains(Path.AltDirectorySeparatorChar))
        {
            return path;
        }
        string besideExecutable = Path.Combine(AppContext.BaseDirectory, path);
        if (File.Exists(besideExecutable))
        {
            return besideExecutable;
        }
        return path;
    }

    private static int UsageError(string message)
    {
        Console.Error.WriteLine($"NifeEngine: error: {message}");
        Console.Error.WriteLine("usage: NifeEngine [--plugin <path>] [--test]");
        return ExitUsage;
    }

    private static void PrintUsage()
    {
        Console.WriteLine("usage: NifeEngine [--plugin <path>] [--test]");
        Console.WriteLine();
        Console.WriteLine("  --plugin <path>  gameplay plugin library (default: libgameplay.so on Unix, gameplay.dll on Windows)");
        Console.WriteLine("  --test           run the headless 120-frame simulation check");
        Console.WriteLine();
        Console.WriteLine("Interactive controls: Space pauses, Left/Right change time scale, Esc quits.");
    }
}
