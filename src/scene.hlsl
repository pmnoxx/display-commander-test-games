// The scene of the test games: a tiled floor, brick pillars, spinning crates, and characters that play with balloons. Only the characters
// come from a file. The vertices of everything else are made from their numbers, its textures are drawn once at the start (TexturePS).
//
// One frame: the shadow map (...ShadowVS), the picture in HDR (boxes, characters and the lines around them, balloons, gas), the rest of the
// work for --gpu, which is not shown (LoadVS + BoxPS), and tone mapping into the back buffer (ScreenVS + FinalPS).

cbuffer Frame : register(b0) {
    row_major float4x4 world_to_screen;
    row_major float4x4 world_to_shadow;
    float3 eye;
    float loop;  // 0 to 1 within a minute, then again
    float3 to_sun;
    uint layer;  // the texture that TexturePS draws
};

Texture2DArray<float4> textures : register(t0);  // colour and height
Texture2D<float> shadow_map : register(t1);
Texture2D<float> scene_depth : register(t2);
Texture2D<float4> picture : register(t3);
SamplerState texture_sampler : register(s0);
SamplerComparisonState shadow_sampler : register(s1);

static const float kTurn = 6.2831853;
static const float3 kUp = float3(0, 1, 0);
static const float3 kSun = float3(3.2, 2.9, 2.4);
static const float3 kSky = float3(0.30, 0.38, 0.50);
static const float3 kHaze = float3(0.50, 0.62, 0.80);

// The textures.
static const uint kTiles = 0;
static const uint kBricks = 1;
static const uint kWood = 2;
static const uint kClouds = 3;
static const float kTextureSize = 1024;

float Random(uint n) {  // 0 to 1
    n = (n ^ 61) ^ (n >> 16);
    n *= 9;
    n ^= n >> 4;
    n *= 0x27d4eb2d;
    n ^= n >> 15;
    return (n & 0xffff) / 65535.0;
}

// ---- light ----

float Sun(float3 world, float3 normal) {  // how much of it gets there, 0 to 1
    const float4 place = mul(float4(world + 0.12 * normal + 0.06 * to_sun, 1), world_to_shadow);
    float sun = 0;
    [unroll] for (int y = -2; y <= 2; ++y) {
        [unroll] for (int x = -2; x <= 2; ++x) {
            sun += shadow_map.SampleCmpLevelZero(shadow_sampler, place.xy * float2(0.5, -0.5) + 0.5, place.z, int2(x, y)) / 25;
        }
    }
    return sun;
}

float3 Haze(float3 colour, float3 world) { return lerp(kHaze, colour, exp(-0.008 * distance(eye, world))); }

float4 Surface(float3 colour, float gloss, float3 normal, float3 world, float sun) {
    const float3 halfway = normalize(to_sun + normalize(eye - world));
    sun *= saturate(dot(normal, to_sun));
    const float3 light = sun * kSun + (0.6 + 0.4 * normal.y) * kSky;
    return float4(Haze(colour * light + sun * gloss * pow(saturate(dot(normal, halfway)), 60), world), 1);
}

// ---- the picture on the whole screen, or a whole texture ----

struct Screen {
    float4 position : SV_Position;
    float2 uv : TEXCOORD;
};

Screen ScreenVS(uint number : SV_VertexID) {  // one triangle that covers everything
    Screen s;
    s.uv = float2((number << 1) & 2, number & 2);
    s.position = float4(s.uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return s;
}

float4 FinalPS(Screen s) : SV_Target {
    const float4 scene = picture.SampleLevel(texture_sampler, s.uv, 0);
    const float3 sky = lerp(kHaze, float3(0.10, 0.25, 0.65), saturate(1 - 2 * s.uv.y));
    const float3 light = scene.rgb + (1 - scene.a) * sky;
    const float3 mapped = light * (2.51 * light + 0.03) / (light * (2.43 * light + 0.59) + 0.14);  // ACES
    return float4(pow(saturate(mapped), 1 / 2.2), 1);
}

// ---- boxes ----

struct Box {
    float3 center;
    float3 size;  // half of it
    float turns;
    uint material;
};

// 0: the floor. 1: the big crate in the middle. Then in turn a pillar and the crate above it.
Box GetBox(uint number) {
    Box box;
    box.center = float3(0, -1, 0);
    box.size = float3(160, 1, 160);
    box.turns = 0;
    box.material = kTiles;
    if (number == 1) {
        box.center = float3(0, 9, 0);
        box.size = 5;
        box.turns = 5 * loop;
        box.material = kWood;
    } else if (number > 1) {
        const uint place = (number - 2) / 2;
        const float2 random = float2(Random(place), Random(place + 9999));
        const float height = 1 + 8 * random.x * random.x;
        box.center.xz = 7 * (float2(place % 32, place / 32) - 15.5) + 4 * (random - 0.5);
        if (number % 2 == 0) {
            box.center.y = 0.5 * height;
            box.size = float3(0.6 + 0.6 * random.y, 0.5 * height, 0.6 + 0.6 * random.y);
            box.material = kBricks;
        } else {
            box.center.y = height + 1.3;
            box.size = 0.5 + 0.3 * random.x;
            box.turns = floor(10 + 20 * random.y) * loop;
            box.material = kWood;
        }
        // None below the big crate, and none where the characters are and where the camera flies: a circle of 40 m.
        const float from_middle = length(box.center.xz);
        if (from_middle < 12 || (from_middle > 31 && from_middle < 44)) box.size = 0;
    }
    return box;
}

struct BoxVertex {
    float4 screen : SV_Position;
    float3 world : POSITION;
    float3 normal : NORMAL;
    float3 right : TANGENT;
    float3 up : BINORMAL;
    float3 uv : TEXCOORD;  // z: the texture
};

BoxVertex BoxVS(uint number : SV_VertexID, uint box_number : SV_InstanceID) {
    static const float2 corners[6] = {{-1, -1}, {-1, 1}, {1, 1}, {-1, -1}, {1, 1}, {1, -1}};
    const Box box = GetBox(box_number);
    const float2 corner = corners[number % 6];
    const uint face = number / 6;
    const uint axis = face % 3;
    const float3 normal = float3(axis == 0, axis == 1, axis == 2) * (face < 3 ? 1.0 : -1.0);
    const float3 up = axis == 1 ? float3(0, 0, 1) : kUp;
    const float3 right = cross(normal, up);
    float sine, cosine;
    sincos(kTurn * box.turns, sine, cosine);
    const float3x3 rotation = {cosine, 0, -sine, 0, 1, 0, sine, 0, cosine};
    BoxVertex v;
    v.world = mul((normal + corner.x * right + corner.y * up) * box.size, rotation) + box.center;
    v.screen = mul(float4(v.world, 1), world_to_screen);
    v.normal = mul(normal, rotation);
    v.right = mul(right, rotation);
    v.up = mul(up, rotation);
    // A crate has the whole texture on every side, floor and pillars have one every 4 m.
    const float2 meters = corner * float2(dot(abs(right), box.size), dot(abs(up), box.size));
    v.uv = float3((box.material == kWood ? 0.5 * corner + 0.5 : 0.25 * meters) * float2(1, -1), box.material);
    return v;
}

float4 BoxShadowVS(uint number : SV_VertexID, uint box_number : SV_InstanceID) : SV_Position {
    return mul(float4(BoxVS(number, box_number).world, 1), world_to_shadow);
}

// The floor from a flat angle: anisotropic filtering has to take all of its samples.
BoxVertex LoadVS(uint number : SV_VertexID) {
    const Screen s = ScreenVS(number);
    BoxVertex v;
    v.screen = s.position;
    v.world = float3(20 * s.uv.x, 0, 20 * s.uv.y);
    v.normal = kUp;
    v.right = float3(1, 0, 0);
    v.up = float3(0, 0, 1);
    v.uv = float3(s.uv * float2(0.25, 4), kTiles);
    return v;
}

float4 BoxPS(BoxVertex v) : SV_Target {
    // The slope of the height makes the bumps.
    const float4 surface = textures.Sample(texture_sampler, v.uv);
    const float2 slope = float2(textures.Sample(texture_sampler, v.uv + float3(1 / kTextureSize, 0, 0)).a,
                                textures.Sample(texture_sampler, v.uv - float3(0, 1 / kTextureSize, 0)).a) - surface.a;
    const float3 normal = normalize(v.normal - 5 * (slope.x * v.right + slope.y * v.up));
    return Surface(surface.rgb, v.uv.z < 0.5 ? 1.0 : 0.15, normal, v.world, Sun(v.world, v.normal));  // the tiles are polished
}

// ---- characters ----

// Each one blows up a balloon, is carried up by it, lets gas out to come down again and lets go of it, all within ten seconds. How they move
// is calculated once at the start, see character.cpp. There is one mesh for all of them.
static const uint kCharacters = 64;
static const uint kFrames = 600;
static const uint kPuffs = 128;

struct Skin {
    float3 position;
    float3 normal;
    float2 uv;
    uint4 bones;
    float4 weights;
};

struct Bone {
    row_major float3x4 place;
};

struct Balloon {  // two balls and the skin around both
    float3 neck;
    float size;
    float3 top;
    float height;  // of the character above the floor
};

cbuffer Material : register(b1) {
    float4 paint_colour;
    float3 shade_colour;  // times the paint, where the sun doesn't get
    float cutoff;
    float shirt;  // 1: every character has its own colour here
    float hair;
    uint bone_count;
};

StructuredBuffer<Skin> skin : register(t4);
StructuredBuffer<Bone> bones : register(t5);
StructuredBuffer<Balloon> balloons : register(t6);
Texture2D<float4> paint : register(t7);

float Time(uint who) { return frac(6 * loop + Random(who + 300)); }  // 0 to 1 within the ten seconds

float3 BalloonColour(uint who) { return 0.04 + 0.8 * saturate(abs(6 * frac(Random(who + 100) + float3(0, 0.6667, 0.3333)) - 3) - 1); }

float3 HairColour(uint who) {  // times brown
    static const float3 colours[8] = {{1, 1, 1}, {0.2, 0.3, 0.5}, {6, 9, 9}, {3.3, 1.2, 1.2}, {4.5, 9, 18}, {6.5, 6, 17}, {0.4, 1.3, 6}, {1, 1, 1}};
    return colours[who * 5 % 8];
}

// They stand in two rows next to the way of the camera and look at it.
float3 Outward(uint who) {
    float3 outward = 0;
    sincos(kTurn * who / kCharacters, outward.z, outward.x);
    return outward;
}

float3 Turned(uint who, float3 way) {  // `way` as the character sees it: to the right, up, forward
    const float3 forward = normalize(Outward(who) + 1.2 * (Random(who) - 0.5) * cross(kUp, Outward(who)));
    return way.x * cross(kUp, forward) + way.y * kUp + way.z * forward;
}

float3 World(uint who, float3 place) { return (34.3 + 2.4 * (who % 2)) * Outward(who) + Turned(who, place); }

struct Person {
    float4 screen : SV_Position;
    float3 world : POSITION;
    float3 normal : NORMAL;
    float2 uv : TEXCOORD;
    nointerpolation float3 colour : COLOR;
};

Person PersonVS(uint number : SV_VertexID, uint who : SV_InstanceID) {
    const Skin s = skin[number];
    const float frame = kFrames * Time(who);
    float3x4 place = 0;
    [unroll] for (uint i = 0; i < 4; ++i) {
        place += s.weights[i] * lerp(bones[(uint)frame % kFrames * bone_count + s.bones[i]].place,
                                     bones[((uint)frame + 1) % kFrames * bone_count + s.bones[i]].place, frac(frame));
    }
    Person p;
    p.world = World(who, mul(place, float4(s.position, 1)));
    p.normal = normalize(Turned(who, mul((float3x3)place, s.normal)));
    p.screen = mul(float4(p.world, 1), world_to_screen);
    p.uv = s.uv;
    p.colour = paint_colour.rgb * lerp(1, 0.2 + 0.8 * BalloonColour(who), shirt) * lerp(1, HairColour(who), hair);
    return p;
}

float4 PersonShadowVS(uint number : SV_VertexID, uint who : SV_InstanceID) : SV_Position {
    return mul(float4(PersonVS(number, who).world, 1), world_to_shadow);
}

// What has to be in the HDR picture so that FinalPS makes exactly this colour of it.
float3 Painted(float3 colour) {
    colour = min(colour, 0.95);
    const float3 a = 2.43 * colour - 2.51;
    const float3 b = 0.59 * colour - 0.03;
    return (-b - sqrt(b * b - 0.56 * a * colour)) / (2 * a);
}

float4 PersonPS(Person p, bool front : SV_IsFrontFace) : SV_Target {
    float4 colour = paint.Sample(texture_sampler, p.uv);
    colour.rgb *= p.colour;
    clip(colour.a * paint_colour.a - cutoff);
    // Two tones as in a cartoon, not a smooth one.
    const float3 normal = normalize(front ? p.normal : -p.normal);
    const float lit = smoothstep(0, 0.12, dot(normal, to_sun)) * Sun(p.world, normal);
    return float4(Haze(Painted(colour.rgb * lerp(0.8 * shade_colour, 1, lit)), p.world), 1);
}

// The lines around them: a slightly bigger copy, of which only the far side is drawn.
Person OutlineVS(uint number : SV_VertexID, uint who : SV_InstanceID) {
    Person p = PersonVS(number, who);
    p.world += 0.001 * min(distance(eye, p.world), 12) * p.normal;
    p.screen = mul(float4(p.world, 1), world_to_screen);
    return p;
}

float4 OutlinePS(Person p) : SV_Target { return float4(Haze(0.15 * paint.Sample(texture_sampler, p.uv).rgb * p.colour, p.world), 1); }

// ---- balloons ----

struct BalloonVertex {
    float4 screen : SV_Position;
    float3 world : POSITION;
    float3 normal : NORMAL;
    nointerpolation float3 colour : COLOR;
};

Balloon GetBalloon(uint who, float time) {
    const Balloon a = balloons[(uint)(kFrames * time) % kFrames];
    const Balloon b = balloons[((uint)(kFrames * time) + 1) % kFrames];
    const float part = frac(kFrames * time);
    Balloon balloon;
    balloon.neck = World(who, lerp(a.neck, b.neck, part));
    balloon.size = lerp(a.size, b.size, part);
    balloon.top = World(who, lerp(a.top, b.top, part));
    balloon.height = 0;
    return balloon;
}

static const uint kSides = 48;
static const uint kRings = 12;  // on each ball
static const float kNeckSize = 0.02;

BalloonVertex BalloonVS(uint number : SV_VertexID, uint who : SV_InstanceID) {
    static const uint2 corners[6] = {{0, 0}, {1, 1}, {0, 1}, {0, 0}, {1, 0}, {1, 1}};
    const uint2 place = uint2(number / 6 % kSides, number / 6 / kSides) + corners[number % 6];
    const bool on_top = place.y <= kRings;
    const Balloon balloon = GetBalloon(who, Time(who));
    // The skin leaves the balls where one plane touches both.
    const float3 way = balloon.top - balloon.neck;
    const float edge = acos(clamp((kNeckSize - balloon.size) / length(way), -1, 1));
    const float down = on_top ? edge * place.y / kRings : lerp(edge, 0.5 * kTurn, (place.y - kRings - 1.0) / kRings);
    const float around = kTurn * place.x / kSides;
    const float3 axis = normalize(way);
    const float3 right = normalize(cross(axis, abs(axis.y) < 0.9 ? kUp : float3(1, 0, 0)));
    BalloonVertex v;
    v.normal = cos(down) * axis + sin(down) * (cos(around) * right + sin(around) * cross(right, axis));
    v.world = on_top ? balloon.top + balloon.size * v.normal : balloon.neck + kNeckSize * v.normal;
    v.screen = mul(float4(v.world, 1), world_to_screen);
    v.colour = BalloonColour(who);
    return v;
}

float4 BalloonShadowVS(uint number : SV_VertexID, uint who : SV_InstanceID) : SV_Position {
    return mul(float4(BalloonVS(number, who).world, 1), world_to_shadow);
}

float4 BalloonPS(BalloonVertex v) : SV_Target {
    const float3 normal = normalize(v.normal);
    // The light goes through it, so there is no hard edge to the dark side.
    const float3 halfway = normalize(to_sun + normalize(eye - v.world));
    const float round = 0.5 + 0.5 * dot(normal, to_sun);
    const float sun = Sun(v.world, normal);
    const float3 light = (0.25 + 0.75 * sun) * round * round * kSun + (0.6 + 0.4 * normal.y) * kSky;
    return float4(Haze(v.colour * light + 2 * sun * pow(saturate(dot(normal, halfway)), 80), v.world), 1);
}

// ---- gas ----

struct Gas {
    float4 screen : SV_Position;
    float3 world : POSITION;
    float3 normal : NORMAL;  // at the edge
    float4 colour : COLOR;   // a: how thick it is
    float2 uv : TEXCOORD0;   // -1 to 1
    float2 cloud : TEXCOORD1;
};

// A puff leaves the neck of the balloon, rises, gets bigger and thinner and is gone after 2.5 seconds.
Gas GasVS(uint number : SV_VertexID, uint puff : SV_InstanceID) {
    static const float2 corners[6] = {{-1, -1}, {-1, 1}, {1, 1}, {-1, -1}, {1, 1}, {1, -1}};
    const uint who = puff / kPuffs;
    const float born = lerp(0.6, 0.97, (puff % kPuffs) / (float)kPuffs);
    const float age = 10 * frac(Time(who) - born);
    const Balloon balloon = GetBalloon(who, born);
    const float3 random = float3(Random(puff), Random(puff + 5000), Random(puff + 10000));
    const float3 drift = 0.4 * (random - 0.5) + 0.15 * kUp;
    const float3 center = balloon.neck + normalize(balloon.neck - balloon.top) * (1 - exp(-3 * age)) + age * drift;
    const float left = saturate(1 - age / 2.5);
    const float3 to_eye = normalize(eye - center);
    const float3 right = normalize(cross(to_eye, kUp));
    Gas g;
    g.uv = corners[number];
    g.normal = g.uv.x * right + g.uv.y * cross(right, to_eye);
    g.world = center + (left > 0 ? 0.05 + 0.6 * (1 - exp(-1.5 * age)) : 0) * g.normal;
    g.screen = mul(float4(g.world, 1), world_to_screen);
    g.colour = float4(0.08 + 0.8 * BalloonColour(who), 0.9 * left * left);
    g.cloud = 0.2 * g.uv + random.xy + 0.05 * age;
    return g;
}

float Distance(float depth) { return 0.1 * 400 / (400 - depth * (400 - 0.1)); }  // see SetFrame for near and far

float4 GasPS(Gas g) : SV_Target {
    const float bulge = saturate(1 - dot(g.uv, g.uv));
    const float noise = textures.Sample(texture_sampler, float3(g.cloud, kClouds)).a;
    // It ends softly where it touches something.
    const float room = Distance(scene_depth.Load(int3(g.screen.xy, 0))) - Distance(g.screen.z);
    const float thick = g.colour.a * smoothstep(0.1, 0.7, bulge * (0.3 + 1.4 * noise)) * saturate(3 * room);
    const float3 normal = normalize(g.normal + sqrt(bulge) * normalize(eye - g.world));
    const float3 light = Sun(g.world, 0) * (0.4 + 0.3 * dot(normal, to_sun)) * kSun + kSky;
    return float4(Haze(g.colour.rgb * light, g.world), 1) * thick;
}

// ---- textures ----

float Noise(float2 position, uint period) {  // smooth, starts again after `period`
    const uint2 cell = (uint2)position;
    const uint4 near = uint4(cell, cell + 1) % period;
    const float2 part = smoothstep(0, 1, frac(position));
    return lerp(lerp(Random(near.x + 1000 * near.y), Random(near.z + 1000 * near.y), part.x),
                lerp(Random(near.x + 1000 * near.w), Random(near.z + 1000 * near.w), part.x), part.y);
}

float4 TexturePS(Screen s) : SV_Target {
    const float2 uv = s.uv;
    float grain = 0;
    [unroll] for (uint i = 0; i < 5; ++i) grain += Noise(uv * (8u << i), 8u << i) * exp2(-(int)i - 1);
    if (layer == kClouds) return grain;
    float3 colour;
    float block;  // 1 on a tile, brick or plank, 0 in the gap
    if (layer == kTiles) {
        const float2 tile = 4 * uv;
        const float2 edge = abs(frac(tile) - 0.5);
        block = smoothstep(0.495, 0.475, max(edge.x, edge.y));
        colour = lerp(float3(0.34, 0.31, 0.27), float3(0.16, 0.19, 0.23), Random((uint)tile.x + 4 * (uint)tile.y + 17));
    } else if (layer == kBricks) {
        float2 brick = float2(4, 12) * uv;
        brick.x += 0.5 * ((uint)brick.y % 2);
        const float2 edge = abs(frac(brick) - 0.5);
        block = smoothstep(0.49, 0.46, edge.x) * smoothstep(0.47, 0.38, edge.y);
        colour = lerp(float3(0.28, 0.08, 0.05), float3(0.52, 0.21, 0.12), Random((uint)brick.x % 4 + 4 * (uint)brick.y + 99));
    } else {
        const float2 border = min(uv, 1 - uv);
        const float from_side = min(border.x, border.y);
        const bool frame = from_side < 0.12;
        const float2 along = frame && border.y < border.x ? uv.yx : uv;  // y: the way the fibres go
        const float plank = 6 * uv.x;
        block = frame ? smoothstep(0.12, 0.11, from_side) * smoothstep(0, 0.01, from_side) : smoothstep(0.49, 0.45, abs(frac(plank) - 0.5));
        grain = 0.5 * grain + 0.5 * Noise(along * float2(128, 4), 128);
        colour = lerp(float3(0.42, 0.24, 0.10), float3(0.58, 0.38, 0.18), frame ? 1 : Random((uint)plank + 5));
    }
    return float4(lerp(0.05, colour * (0.5 + grain), block), block * (0.8 + 0.2 * grain));
}
