namespace NifeEngine;

internal static class Renderer
{
    public const int Width = 960;
    public const int Height = 600;
    private const float GroundY = -2.7f;
    private const float Ambient = 0.34f;
    private const float Diffuse = 0.72f;

    private static readonly float LightX;
    private static readonly float LightY;
    private static readonly float LightZ;
    private static readonly Mesh Crystal;
    private static readonly Mesh Cube;
    private static readonly Mesh Octahedron;

    private sealed class Mesh
    {
        public readonly float[] Vertices;
        public readonly float[] Normals;

        public Mesh(float[] vertices)
        {
            Vertices = vertices;
            Normals = new float[vertices.Length];
            for (int i = 0; i < vertices.Length; i += 9)
            {
                float ax = vertices[i];
                float ay = vertices[i + 1];
                float az = vertices[i + 2];
                float bx = vertices[i + 3];
                float by = vertices[i + 4];
                float bz = vertices[i + 5];
                float cx = vertices[i + 6];
                float cy = vertices[i + 7];
                float cz = vertices[i + 8];
                float ux = bx - ax;
                float uy = by - ay;
                float uz = bz - az;
                float vx = cx - ax;
                float vy = cy - ay;
                float vz = cz - az;
                float nx = uy * vz - uz * vy;
                float ny = uz * vx - ux * vz;
                float nz = ux * vy - uy * vx;
                float mx = (ax + bx + cx) / 3.0f;
                float my = (ay + by + cy) / 3.0f;
                float mz = (az + bz + cz) / 3.0f;
                if (nx * mx + ny * my + nz * mz < 0.0f)
                {
                    nx = -nx;
                    ny = -ny;
                    nz = -nz;
                }
                float length = MathF.Sqrt(nx * nx + ny * ny + nz * nz);
                if (length > 1.0e-12f)
                {
                    nx /= length;
                    ny /= length;
                    nz /= length;
                }
                Normals[i] = nx;
                Normals[i + 1] = ny;
                Normals[i + 2] = nz;
            }
        }
    }

    static Renderer()
    {
        const float lx = 0.42f;
        const float ly = 0.82f;
        const float lz = 0.56f;
        float length = MathF.Sqrt(lx * lx + ly * ly + lz * lz);
        LightX = lx / length;
        LightY = ly / length;
        LightZ = lz / length;
        Crystal = new Mesh(BuildCrystal());
        Cube = new Mesh(BuildCube());
        Octahedron = new Mesh(BuildOctahedron());
    }

    public static void Initialize()
    {
        Native.glViewport(0, 0, Width, Height);
        Native.glEnable(Gl.DepthTest);
        Native.glDepthFunc(Gl.Lequal);
        Native.glShadeModel(Gl.Flat);
        Native.glClearColor(0.058f, 0.045f, 0.037f, 1.0f);
    }

    public static void DrawFrame(GameplayPlugin plugin, int count, float time)
    {
        Native.glClear(Gl.ColorBufferBit | Gl.DepthBufferBit);
        SetProjection();
        Native.glMatrixMode(Gl.ModelView);
        Native.glLoadIdentity();
        Native.glRotatef(17.0f, 1.0f, 0.0f, 0.0f);
        Native.glTranslatef(0.0f, -3.8f, -13.0f);
        DrawGrid();
        for (int id = 0; id < count; id++)
        {
            EntitySample sample = Simulation.Sample(plugin, id, time);
            DrawEntity(in sample);
        }
    }

    private static void SetProjection()
    {
        const double near = 0.5;
        const double far = 80.0;
        double top = near * Math.Tan(45.0 * Math.PI / 360.0);
        double right = top * Width / Height;
        Native.glMatrixMode(Gl.Projection);
        Native.glLoadIdentity();
        Native.glFrustum(-right, right, -top, top, near, far);
    }

    private static void DrawGrid()
    {
        const int extent = 8;
        Native.glBegin(Gl.Lines);
        for (int i = -extent; i <= extent; i++)
        {
            float position = i;
            if (i == 0)
            {
                Native.glColor3f(0.46f, 0.32f, 0.22f);
            }
            else if (i % 4 == 0)
            {
                Native.glColor3f(0.29f, 0.22f, 0.17f);
            }
            else
            {
                Native.glColor3f(0.19f, 0.145f, 0.115f);
            }
            Native.glVertex3f(-extent, GroundY, position);
            Native.glVertex3f(extent, GroundY, position);
            Native.glVertex3f(position, GroundY, -extent);
            Native.glVertex3f(position, GroundY, extent);
        }
        Native.glEnd();
    }

    private static void DrawEntity(in EntitySample sample)
    {
        float baseR = ((sample.Color >> 16) & 255) / 255.0f;
        float baseG = ((sample.Color >> 8) & 255) / 255.0f;
        float baseB = (sample.Color & 255) / 255.0f;
        Mesh mesh = sample.Kind switch
        {
            0 => Crystal,
            1 => Cube,
            _ => Octahedron
        };
        float spinRadians = sample.Spin * (MathF.PI / 180.0f);
        float cosine = MathF.Cos(spinRadians);
        float sine = MathF.Sin(spinRadians);

        Native.glPushMatrix();
        Native.glTranslatef(sample.X, sample.Y, sample.Z);
        Native.glRotatef(sample.Spin, 0.0f, 1.0f, 0.0f);
        Native.glScalef(sample.Scale, sample.Scale, sample.Scale);
        Native.glBegin(Gl.Triangles);
        float[] vertices = mesh.Vertices;
        float[] normals = mesh.Normals;
        for (int i = 0; i < vertices.Length; i += 9)
        {
            float nx = normals[i];
            float ny = normals[i + 1];
            float nz = normals[i + 2];
            float wx = nx * cosine + nz * sine;
            float wz = -nx * sine + nz * cosine;
            float dot = wx * LightX + ny * LightY + wz * LightZ;
            if (dot < 0.0f)
            {
                dot = 0.0f;
            }
            float shade = Ambient + Diffuse * dot;
            Native.glColor3f(Clamp01(baseR * shade), Clamp01(baseG * shade), Clamp01(baseB * shade));
            Native.glVertex3f(vertices[i], vertices[i + 1], vertices[i + 2]);
            Native.glVertex3f(vertices[i + 3], vertices[i + 4], vertices[i + 5]);
            Native.glVertex3f(vertices[i + 6], vertices[i + 7], vertices[i + 8]);
        }
        Native.glEnd();
        Native.glPopMatrix();
    }

    private static float Clamp01(float value) => value < 0.0f ? 0.0f : value > 1.0f ? 1.0f : value;

    private static void AddTriangle(List<float> output, float ax, float ay, float az, float bx, float by, float bz, float cx, float cy, float cz)
    {
        output.Add(ax);
        output.Add(ay);
        output.Add(az);
        output.Add(bx);
        output.Add(by);
        output.Add(bz);
        output.Add(cx);
        output.Add(cy);
        output.Add(cz);
    }

    private static void AddQuad(List<float> output, float ax, float ay, float az, float bx, float by, float bz, float cx, float cy, float cz, float dx, float dy, float dz)
    {
        AddTriangle(output, ax, ay, az, bx, by, bz, cx, cy, cz);
        AddTriangle(output, ax, ay, az, cx, cy, cz, dx, dy, dz);
    }

    private static float[] BuildCrystal()
    {
        const int sides = 6;
        const float radius = 0.55f;
        const float topY = 2.0f;
        const float upperY = 0.75f;
        const float lowerY = -0.55f;
        const float bottomY = -2.0f;
        List<float> output = new();
        for (int i = 0; i < sides; i++)
        {
            float a0 = i * MathF.Tau / sides;
            float a1 = (i + 1) * MathF.Tau / sides;
            float x0 = MathF.Cos(a0) * radius;
            float z0 = MathF.Sin(a0) * radius;
            float x1 = MathF.Cos(a1) * radius;
            float z1 = MathF.Sin(a1) * radius;
            AddTriangle(output, 0.0f, topY, 0.0f, x0, upperY, z0, x1, upperY, z1);
            AddTriangle(output, x0, upperY, z0, x0, lowerY, z0, x1, lowerY, z1);
            AddTriangle(output, x0, upperY, z0, x1, lowerY, z1, x1, upperY, z1);
            AddTriangle(output, 0.0f, bottomY, 0.0f, x1, lowerY, z1, x0, lowerY, z0);
        }
        return output.ToArray();
    }

    private static float[] BuildCube()
    {
        const float h = 0.78f;
        List<float> output = new();
        AddQuad(output, -h, -h, h, h, -h, h, h, h, h, -h, h, h);
        AddQuad(output, h, -h, -h, -h, -h, -h, -h, h, -h, h, h, -h);
        AddQuad(output, h, -h, h, h, -h, -h, h, h, -h, h, h, h);
        AddQuad(output, -h, -h, -h, -h, -h, h, -h, h, h, -h, h, -h);
        AddQuad(output, -h, h, h, h, h, h, h, h, -h, -h, h, -h);
        AddQuad(output, -h, -h, -h, h, -h, -h, h, -h, h, -h, -h, h);
        return output.ToArray();
    }

    private static float[] BuildOctahedron()
    {
        const float r = 1.0f;
        float[] ringX = { r, 0.0f, -r, 0.0f };
        float[] ringZ = { 0.0f, r, 0.0f, -r };
        List<float> output = new();
        for (int i = 0; i < 4; i++)
        {
            int next = (i + 1) % 4;
            AddTriangle(output, 0.0f, r, 0.0f, ringX[i], 0.0f, ringZ[i], ringX[next], 0.0f, ringZ[next]);
            AddTriangle(output, 0.0f, -r, 0.0f, ringX[next], 0.0f, ringZ[next], ringX[i], 0.0f, ringZ[i]);
        }
        return output.ToArray();
    }
}
