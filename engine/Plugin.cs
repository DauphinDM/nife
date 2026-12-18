using System.Runtime.InteropServices;

namespace NifeEngine;

internal sealed class PluginException : Exception
{
    public PluginException(string message, Exception? inner = null) : base(message, inner) { }
}

[UnmanagedFunctionPointer(CallingConvention.Cdecl)]
internal delegate int EntityCountDelegate();

[UnmanagedFunctionPointer(CallingConvention.Cdecl)]
internal delegate int EntityKindDelegate(int id);

[UnmanagedFunctionPointer(CallingConvention.Cdecl)]
internal delegate float EntityFloatDelegate(int id, float time);

[UnmanagedFunctionPointer(CallingConvention.Cdecl)]
internal delegate int EntityColorDelegate(int id, float time);

internal sealed class GameplayPlugin
{
    public readonly IntPtr Handle;
    public EntityCountDelegate EntityCount { get; }
    public EntityKindDelegate EntityKind { get; }
    public EntityFloatDelegate EntityX { get; }
    public EntityFloatDelegate EntityY { get; }
    public EntityFloatDelegate EntityZ { get; }
    public EntityFloatDelegate EntityScale { get; }
    public EntityFloatDelegate EntitySpin { get; }
    public EntityColorDelegate EntityColor { get; }

    private GameplayPlugin(
        IntPtr handle,
        EntityCountDelegate entityCount,
        EntityKindDelegate entityKind,
        EntityFloatDelegate entityX,
        EntityFloatDelegate entityY,
        EntityFloatDelegate entityZ,
        EntityFloatDelegate entityScale,
        EntityFloatDelegate entitySpin,
        EntityColorDelegate entityColor)
    {
        Handle = handle;
        EntityCount = entityCount;
        EntityKind = entityKind;
        EntityX = entityX;
        EntityY = entityY;
        EntityZ = entityZ;
        EntityScale = entityScale;
        EntitySpin = entitySpin;
        EntityColor = entityColor;
    }

    public static GameplayPlugin Load(string path)
    {
        IntPtr handle;
        try
        {
            handle = NativeLibrary.Load(path);
        }
        catch (Exception ex)
        {
            throw new PluginException($"could not load plugin '{path}': {ex.Message}", ex);
        }

        try
        {
            return new GameplayPlugin(
                handle,
                Export<EntityCountDelegate>(handle, path, "EntityCount"),
                Export<EntityKindDelegate>(handle, path, "EntityKind"),
                Export<EntityFloatDelegate>(handle, path, "EntityX"),
                Export<EntityFloatDelegate>(handle, path, "EntityY"),
                Export<EntityFloatDelegate>(handle, path, "EntityZ"),
                Export<EntityFloatDelegate>(handle, path, "EntityScale"),
                Export<EntityFloatDelegate>(handle, path, "EntitySpin"),
                Export<EntityColorDelegate>(handle, path, "EntityColor"));
        }
        catch
        {
            NativeLibrary.Free(handle);
            throw;
        }
    }

    private static T Export<T>(IntPtr handle, string path, string name) where T : Delegate
    {
        if (!NativeLibrary.TryGetExport(handle, name, out IntPtr address))
        {
            throw new PluginException($"plugin '{path}' is missing required export '{name}'");
        }
        try
        {
            return Marshal.GetDelegateForFunctionPointer<T>(address);
        }
        catch (Exception ex)
        {
            throw new PluginException($"plugin '{path}' has an invalid export '{name}': {ex.Message}", ex);
        }
    }
}
