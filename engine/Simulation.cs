namespace NifeEngine;

internal sealed class SimulationException : Exception
{
    public SimulationException(string message) : base(message) { }
}

internal struct EntitySample
{
    public int Kind;
    public float X;
    public float Y;
    public float Z;
    public float Scale;
    public float Spin;
    public int Color;
}

internal static class Simulation
{
    public const float FixedDelta = 1.0f / 60.0f;
    public const int TestFrames = 120;
    public const int MaxEntities = 4096;

    public static int ReadEntityCount(GameplayPlugin plugin)
    {
        int count = plugin.EntityCount();
        if (count <= 0 || count > MaxEntities)
        {
            throw new SimulationException($"plugin returned invalid entity count {count}; expected 1..{MaxEntities}");
        }
        return count;
    }

    public static EntitySample Sample(GameplayPlugin plugin, int id, float time)
    {
        EntitySample sample = new()
        {
            Kind = plugin.EntityKind(id),
            X = plugin.EntityX(id, time),
            Y = plugin.EntityY(id, time),
            Z = plugin.EntityZ(id, time),
            Scale = plugin.EntityScale(id, time),
            Spin = plugin.EntitySpin(id, time),
            Color = plugin.EntityColor(id, time)
        };
        Validate(id, time, in sample);
        return sample;
    }

    public static int Verify(GameplayPlugin plugin)
    {
        int count = ReadEntityCount(plugin);
        float[] startX = new float[count];
        float[] startY = new float[count];
        float[] startZ = new float[count];
        bool[] moved = new bool[count];

        for (int id = 0; id < count; id++)
        {
            EntitySample sample = Sample(plugin, id, 0.0f);
            startX[id] = sample.X;
            startY[id] = sample.Y;
            startZ[id] = sample.Z;
        }

        for (int frame = 1; frame < TestFrames; frame++)
        {
            float time = frame * FixedDelta;
            for (int id = 0; id < count; id++)
            {
                EntitySample sample = Sample(plugin, id, time);
                if (moved[id])
                {
                    continue;
                }
                float dx = sample.X - startX[id];
                float dy = sample.Y - startY[id];
                float dz = sample.Z - startZ[id];
                if (dx * dx + dy * dy + dz * dz > 1.0e-8f)
                {
                    moved[id] = true;
                }
            }
        }

        for (int id = 0; id < count; id++)
        {
            if (!moved[id])
            {
                throw new SimulationException($"entity {id} did not move over {TestFrames} simulated frames");
            }
        }
        return count;
    }

    private static void Validate(int id, float time, in EntitySample sample)
    {
        if (sample.Kind < 0 || sample.Kind > 2)
        {
            throw new SimulationException($"entity {id} returned unsupported kind {sample.Kind} at time {time}");
        }
        if (!float.IsFinite(sample.X) || !float.IsFinite(sample.Y) || !float.IsFinite(sample.Z))
        {
            throw new SimulationException($"entity {id} returned a non-finite position at time {time}");
        }
        if (!float.IsFinite(sample.Scale) || sample.Scale <= 0.0f)
        {
            throw new SimulationException($"entity {id} returned invalid scale {sample.Scale} at time {time}");
        }
        if (!float.IsFinite(sample.Spin))
        {
            throw new SimulationException($"entity {id} returned a non-finite spin at time {time}");
        }
        if (sample.Color < 0 || sample.Color > 0xFFFFFF)
        {
            throw new SimulationException($"entity {id} returned invalid color 0x{sample.Color:X6} at time {time}");
        }
    }
}
