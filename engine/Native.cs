using System.Reflection;
using System.Runtime.InteropServices;

namespace NifeEngine;

internal sealed class PlatformException : Exception
{
    public PlatformException(string message, Exception? inner = null) : base(message, inner) { }
}

[StructLayout(LayoutKind.Explicit, Size = 56)]
internal struct SdlEvent
{
    [FieldOffset(0)]
    public uint Type;

    [FieldOffset(12)]
    public byte KeyState;

    [FieldOffset(13)]
    public byte KeyRepeat;

    [FieldOffset(20)]
    public int KeySym;
}

internal static class Sdl
{
    public const uint InitVideo = 0x00000020;
    public const uint WindowOpenGl = 0x00000002;
    public const uint WindowShown = 0x00000004;
    public const int WindowPosCentered = 0x2FFF0000;
    public const uint Quit = 0x100;
    public const uint KeyDown = 0x300;
    public const int GLContextMajorVersion = 17;
    public const int GLContextMinorVersion = 18;
    public const int GLContextProfileMask = 21;
    public const int GLContextProfileCompatibility = 2;
    public const int GLDoubleBuffer = 5;
    public const int GLDepthSize = 6;
    public const int KeyEscape = 27;
    public const int KeySpace = 32;
    public const int KeyRight = 0x4000004F;
    public const int KeyLeft = 0x40000050;
}

internal static class Gl
{
    public const uint ColorBufferBit = 0x00004000;
    public const uint DepthBufferBit = 0x00000100;
    public const uint DepthTest = 0x0B71;
    public const uint Lequal = 0x0203;
    public const uint Projection = 0x1701;
    public const uint ModelView = 0x1700;
    public const uint Lines = 0x0001;
    public const uint Triangles = 0x0004;
    public const uint Flat = 0x1D00;
}

internal static class Native
{
    private const string SdlLibrary = "SDL2";
    private const string GlLibrary = "GL";
    private const string UnknownSdlError = "unknown SDL error";

    static Native()
    {
        NativeLibrary.SetDllImportResolver(typeof(Native).Assembly, Resolve);
    }

    public static void Initialize()
    {
    }

    private static IntPtr Resolve(string libraryName, Assembly assembly, DllImportSearchPath? searchPath)
    {
        string? mapped = libraryName switch
        {
            SdlLibrary => OperatingSystem.IsWindows()
                ? "SDL2.dll"
                : OperatingSystem.IsMacOS()
                    ? "libSDL2-2.0.0.dylib"
                    : "libSDL2-2.0.so.0",
            GlLibrary => OperatingSystem.IsWindows()
                ? "opengl32.dll"
                : OperatingSystem.IsMacOS()
                    ? "/System/Library/Frameworks/OpenGL.framework/OpenGL"
                    : "libGL.so.1",
            _ => null
        };
        if (mapped is null)
        {
            return IntPtr.Zero;
        }
        if (NativeLibrary.TryLoad(mapped, assembly, searchPath, out IntPtr handle))
        {
            return handle;
        }
        return NativeLibrary.TryLoad(mapped, out handle) ? handle : IntPtr.Zero;
    }

    public static string GetSdlError()
    {
        IntPtr error = SDL_GetError();
        return error == IntPtr.Zero ? UnknownSdlError : Marshal.PtrToStringUTF8(error) ?? UnknownSdlError;
    }

    [DllImport(SdlLibrary, EntryPoint = "SDL_Init", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern int SDL_Init(uint flags);

    [DllImport(SdlLibrary, EntryPoint = "SDL_Quit", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void SDL_Quit();

    [DllImport(SdlLibrary, EntryPoint = "SDL_GetError", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    private static extern IntPtr SDL_GetError();

    [DllImport(SdlLibrary, EntryPoint = "SDL_CreateWindow", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern IntPtr SDL_CreateWindow(
        [MarshalAs(UnmanagedType.LPUTF8Str)] string title,
        int x,
        int y,
        int width,
        int height,
        uint flags);

    [DllImport(SdlLibrary, EntryPoint = "SDL_DestroyWindow", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void SDL_DestroyWindow(IntPtr window);

    [DllImport(SdlLibrary, EntryPoint = "SDL_SetWindowTitle", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void SDL_SetWindowTitle(IntPtr window, [MarshalAs(UnmanagedType.LPUTF8Str)] string title);

    [DllImport(SdlLibrary, EntryPoint = "SDL_GL_SetAttribute", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern int SDL_GL_SetAttribute(uint attribute, int value);

    [DllImport(SdlLibrary, EntryPoint = "SDL_GL_CreateContext", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern IntPtr SDL_GL_CreateContext(IntPtr window);

    [DllImport(SdlLibrary, EntryPoint = "SDL_GL_DeleteContext", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void SDL_GL_DeleteContext(IntPtr context);

    [DllImport(SdlLibrary, EntryPoint = "SDL_GL_SetSwapInterval", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern int SDL_GL_SetSwapInterval(int interval);

    [DllImport(SdlLibrary, EntryPoint = "SDL_GL_SwapWindow", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void SDL_GL_SwapWindow(IntPtr window);

    [DllImport(SdlLibrary, EntryPoint = "SDL_PollEvent", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern int SDL_PollEvent(ref SdlEvent ev);

    [DllImport(SdlLibrary, EntryPoint = "SDL_Delay", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void SDL_Delay(uint milliseconds);

    [DllImport(GlLibrary, EntryPoint = "glViewport", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glViewport(int x, int y, int width, int height);

    [DllImport(GlLibrary, EntryPoint = "glClearColor", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glClearColor(float red, float green, float blue, float alpha);

    [DllImport(GlLibrary, EntryPoint = "glClear", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glClear(uint mask);

    [DllImport(GlLibrary, EntryPoint = "glEnable", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glEnable(uint capability);

    [DllImport(GlLibrary, EntryPoint = "glDepthFunc", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glDepthFunc(uint function);

    [DllImport(GlLibrary, EntryPoint = "glShadeModel", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glShadeModel(uint mode);

    [DllImport(GlLibrary, EntryPoint = "glMatrixMode", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glMatrixMode(uint mode);

    [DllImport(GlLibrary, EntryPoint = "glLoadIdentity", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glLoadIdentity();

    [DllImport(GlLibrary, EntryPoint = "glFrustum", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glFrustum(double left, double right, double bottom, double top, double near, double far);

    [DllImport(GlLibrary, EntryPoint = "glPushMatrix", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glPushMatrix();

    [DllImport(GlLibrary, EntryPoint = "glPopMatrix", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glPopMatrix();

    [DllImport(GlLibrary, EntryPoint = "glTranslatef", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glTranslatef(float x, float y, float z);

    [DllImport(GlLibrary, EntryPoint = "glRotatef", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glRotatef(float angle, float x, float y, float z);

    [DllImport(GlLibrary, EntryPoint = "glScalef", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glScalef(float x, float y, float z);

    [DllImport(GlLibrary, EntryPoint = "glBegin", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glBegin(uint mode);

    [DllImport(GlLibrary, EntryPoint = "glEnd", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glEnd();

    [DllImport(GlLibrary, EntryPoint = "glColor3f", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glColor3f(float red, float green, float blue);

    [DllImport(GlLibrary, EntryPoint = "glVertex3f", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
    public static extern void glVertex3f(float x, float y, float z);
}
