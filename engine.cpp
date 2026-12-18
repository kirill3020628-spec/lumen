// Lumen Blocks — оригинальное воксельное ядро для мобилок (C++17, OpenGL ES 3.0)
// Платформенный слой (Android NDK / GameActivity, EGL, тач-управление) подключается отдельно.
#include <GLES3/gl3.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <memory>
#include <unordered_map>
#include <vector>

namespace lumen {

// ───────────────────────── Конфиг мира ─────────────────────────
enum class WorldSize : int { S864 = 864, S1024 = 1024, S2048 = 2048, S5096 = 5096, Infinite = 0 };

struct WorldConfig {
    WorldSize size = WorldSize::S1024;
    uint32_t seed = 12345;
    bool infinite() const { return size == WorldSize::Infinite; }
    int half() const { return static_cast<int>(size) / 2; }
    bool inBounds(int x, int z) const {
        if (infinite()) return true;
        int h = half();
        return x >= -h && x < h && z >= -h && z < h;
    }
};

constexpr int CS = 16, CH = 128, SEA = 40, ATL = 8, VCELL = 128;
enum Block : uint8_t { AIR, GRASS, DIRT, STONE, SAND, WATER, PLANKS, LOG, TORCH, GLASS };

static int fdiv(int a, int b) { return a >= 0 ? a / b : -((-a + b - 1) / b); }

// ───────────────────────── Шум и рельеф ─────────────────────────
static float hash2(int x, int z, uint32_t s) {
    uint32_t h = uint32_t(x) * 374761393u + uint32_t(z) * 668265263u + s * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    return float((h ^ (h >> 16)) & 0xFFFFFF) / 16777216.f;
}
static float vnoise(float x, float z, uint32_t s) {
    int xi = int(std::floor(x)), zi = int(std::floor(z));
    float fx = x - xi, fz = z - zi;
    fx = fx * fx * (3 - 2 * fx);
    fz = fz * fz * (3 - 2 * fz);
    float a = hash2(xi, zi, s), b = hash2(xi + 1, zi, s);
    float c = hash2(xi, zi + 1, s), d = hash2(xi + 1, zi + 1, s);
    return (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fz;
}
static int terrainHeight(int x, int z, uint32_t s) {
    float n = 0, a = 1, f = 1.f / 96.f, t = 0;
    for (int i = 0; i < 4; i++) { n += vnoise(x * f, z * f, s + i) * a; t += a; a *= .5f; f *= 2; }
    return int(SEA - 6 + (n / t) * 36);
}

// ───────────────────────── Чанк ─────────────────────────
struct Chunk {
    int cx, cz;
    uint8_t b[CS * CH * CS]{};
    GLuint vbo = 0;
    int vcount = 0;
    bool dirty = true;
    std::vector<std::array<int, 3>> torches;  // мировые координаты факелов (для освещения)
    Chunk(int x, int z) : cx(x), cz(z) {}
    ~Chunk() { if (vbo) glDeleteBuffers(1, &vbo); }
    uint8_t& at(int x, int y, int z) { return b[(y * CS + z) * CS + x]; }
};

static void put(Chunk& c, int wx, int y, int wz, uint8_t id) {
    int lx = wx - c.cx * CS, lz = wz - c.cz * CS;
    if (lx < 0 || lx >= CS || lz < 0 || lz >= CS || y < 0 || y >= CH) return;
    c.at(lx, y, lz) = id;
}

// ───────────────────────── Деревни (оригинальные домики) ─────────────────────────
static void buildHouse(Chunk& c, int hx, int hz, uint32_t seed) {
    int fy = std::max(terrainHeight(hx + 2, hz + 2, seed), SEA + 1);
    for (int dx = 0; dx < 5; dx++)
        for (int dz = 0; dz < 5; dz++) {
            int wx = hx + dx, wz = hz + dz, th = terrainHeight(wx, wz, seed);
            for (int y = std::min(th, fy); y < fy; y++) put(c, wx, y, wz, DIRT);
            for (int y = fy; y < fy + 6; y++) put(c, wx, y, wz, AIR);
            put(c, wx, fy, wz, PLANKS);
            bool edge = dx == 0 || dx == 4 || dz == 0 || dz == 4;
            bool corner = (dx % 4 == 0) && (dz % 4 == 0);
            if (edge) for (int y = fy + 1; y <= fy + 3; y++) put(c, wx, y, wz, corner ? LOG : PLANKS);
            put(c, wx, fy + 4, wz, PLANKS);
        }
    put(c, hx + 2, fy + 1, hz, AIR);   // дверь
    put(c, hx + 2, fy + 2, hz, AIR);
    put(c, hx, fy + 2, hz + 2, GLASS); // окно
    put(c, hx + 1, fy + 1, hz + 1, TORCH);
    c.torches.push_back({hx + 1, fy + 1, hz + 1});
}

static void placeVillages(Chunk& c, const WorldConfig& cfg) {
    int ox = c.cx * CS, oz = c.cz * CS;
    for (int cellx = fdiv(ox - 40, VCELL); cellx <= fdiv(ox + CS + 40, VCELL); cellx++)
        for (int cellz = fdiv(oz - 40, VCELL); cellz <= fdiv(oz + CS + 40, VCELL); cellz++) {
            if (hash2(cellx, cellz, cfg.seed ^ 0xBEEF) > 0.18f) continue;  // ~18% клеток — деревня
            int vx = cellx * VCELL + 20 + int(hash2(cellx, cellz, cfg.seed ^ 1) * (VCELL - 40));
            int vz = cellz * VCELL + 20 + int(hash2(cellx, cellz, cfg.seed ^ 2) * (VCELL - 40));
            for (int i = 0; i < 4; i++)
                for (int j = 0; j < 2; j++) {
                    int hx = vx + i * 9, hz = vz + j * 9;
                    if (hash2(hx, hz, cfg.seed ^ 3) < 0.2f) continue;
                    if (hx + 5 <= ox || hx >= ox + CS || hz + 5 <= oz || hz >= oz + CS) continue;
                    if (!cfg.inBounds(hx, hz) || !cfg.inBounds(hx + 4, hz + 4)) continue;
                    if (terrainHeight(hx + 2, hz + 2, cfg.seed) < SEA - 1) continue;  // не в озере
                    buildHouse(c, hx, hz, cfg.seed);
                }
        }
}

static void generate(Chunk& c, const WorldConfig& cfg) {
    for (int x = 0; x < CS; x++)
        for (int z = 0; z < CS; z++) {
            int wx = c.cx * CS + x, wz = c.cz * CS + z;
            if (!cfg.inBounds(wx, wz)) continue;
            int h = std::min(terrainHeight(wx, wz, cfg.seed), CH - 2);
            for (int y = 0; y <= h; y++)
                c.at(x, y, z) = (y == h) ? (h <= SEA + 1 ? SAND : GRASS) : (y > h - 4 ? DIRT : STONE);
            for (int y = h + 1; y <= SEA; y++) c.at(x, y, z) = WATER;
        }
    placeVillages(c, cfg);
    c.dirty = true;
}

// ───────────────────────── Меш ─────────────────────────
static const int FD[6][3] = {{1,0,0},{-1,0,0},{0,1,0},{0,-1,0},{0,0,1},{0,0,-1}};
static const float FV[6][4][3] = {
    {{1,0,0},{1,1,0},{1,1,1},{1,0,1}}, {{0,0,1},{0,1,1},{0,1,0},{0,0,0}},
    {{0,1,1},{1,1,1},{1,1,0},{0,1,0}}, {{0,0,0},{1,0,0},{1,0,1},{0,0,1}},
    {{1,0,1},{1,1,1},{0,1,1},{0,0,1}}, {{0,0,0},{0,1,0},{1,1,0},{1,0,0}}};
static const float SH[6] = {0.80f, 0.80f, 1.00f, 0.50f, 0.90f, 0.90f};  // мягкое «ласковое» затенение граней

static void emitFace(std::vector<float>& v, int f, float x0, float y0, float z0, float x1, float y1, float z1, int tile) {
    const float lo[3] = {x0, y0, z0}, hi[3] = {x1, y1, z1};
    const float UV[4][2] = {{0,0},{0,1},{1,1},{1,0}};
    float u0 = (tile % ATL) / float(ATL), v0 = (tile / ATL) / float(ATL), s = 1.f / ATL;
    float q[4][5];
    for (int i = 0; i < 4; i++) {
        for (int k = 0; k < 3; k++) q[i][k] = FV[f][i][k] ? hi[k] : lo[k];
        q[i][3] = u0 + UV[i][0] * s;
        q[i][4] = v0 + (1.f - UV[i][1]) * s;
    }
    for (int k : {0, 1, 2, 0, 2, 3})
        v.insert(v.end(), {q[k][0], q[k][1], q[k][2], q[k][3], q[k][4], SH[f]});
}
static void emitBox(std::vector<float>& v, float x0, float y0, float z0, float x1, float y1, float z1, int tile) {
    for (int f = 0; f < 6; f++) emitFace(v, f, x0, y0, z0, x1, y1, z1, tile);
}

static bool opaque(uint8_t b) { return b != AIR && b != WATER && b != GLASS && b != TORCH; }
static int tileFor(uint8_t id, int f) {
    switch (id) {
        case GRASS: return f == 2 ? 0 : (f == 3 ? 2 : 1);
        case DIRT: return 2;  case STONE: return 3; case SAND: return 4; case WATER: return 5;
        case PLANKS: return 6; case LOG: return (f == 2 || f == 3) ? 8 : 7;
        case TORCH: return 9; default: return 10;
    }
}

// ───────────────────────── Мир ─────────────────────────
struct World {
    WorldConfig cfg;
    std::unordered_map<int64_t, std::unique_ptr<Chunk>> chunks;
    int view = 6;                       // дальность в чанках, подстраивается под FPS
    static constexpr int VMIN = 3, VMAX = 10;
    float smoothMs = 16.f;

    static int64_t key(int cx, int cz) { return (int64_t(cx) << 32) | uint32_t(cz); }
    Chunk* get(int cx, int cz) {
        auto it = chunks.find(key(cx, cz));
        return it == chunks.end() ? nullptr : it->second.get();
    }
    uint8_t blockAt(int wx, int y, int wz) {
        if (y < 0) return STONE;
        if (y >= CH) return AIR;
        Chunk* c = get(fdiv(wx, CS), fdiv(wz, CS));
        if (!c) return AIR;
        return c->at(wx - c->cx * CS, y, wz - c->cz * CS);
    }

    void mesh(Chunk& c) {
        std::vector<float> v;
        v.reserve(16384);
        for (int y = 0; y < CH; y++)
            for (int z = 0; z < CS; z++)
                for (int x = 0; x < CS; x++) {
                    uint8_t id = c.at(x, y, z);
                    if (!id) continue;
                    if (id == TORCH) {  // тонкий факел, без отсечения граней
                        emitBox(v, x + .4f, y, z + .4f, x + .6f, y + .6f, z + .6f, 9);
                        continue;
                    }
                    for (int f = 0; f < 6; f++) {
                        uint8_t nb = blockAt(c.cx * CS + x + FD[f][0], y + FD[f][1], c.cz * CS + z + FD[f][2]);
                        bool draw = (id == WATER) ? nb == AIR : (!opaque(nb) && nb != id);
                        if (draw) emitFace(v, f, float(x), float(y), float(z), x + 1.f, y + 1.f, z + 1.f, tileFor(id, f));
                    }
                }
        if (!c.vbo) glGenBuffers(1, &c.vbo);
        glBindBuffer(GL_ARRAY_BUFFER, c.vbo);
        glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(float), v.data(), GL_STATIC_DRAW);
        c.vcount = int(v.size() / 6);
        c.dirty = false;
    }

    // Подгрузка по кругу от игрока. Бюджет на кадр — главное для плавности.
    void stream(double px, double pz, int genBudget = 1, int meshBudget = 1) {
        int pcx = fdiv(int(std::floor(px)), CS), pcz = fdiv(int(std::floor(pz)), CS);
        for (auto it = chunks.begin(); it != chunks.end();) {
            Chunk& c = *it->second;
            if (std::abs(c.cx - pcx) > view + 2 || std::abs(c.cz - pcz) > view + 2) it = chunks.erase(it);
            else ++it;
        }
        for (int r = 0; r <= view && genBudget > 0; r++)
            for (int dx = -r; dx <= r && genBudget > 0; dx++)
                for (int dz = -r; dz <= r && genBudget > 0; dz++) {
                    if (std::max(std::abs(dx), std::abs(dz)) != r) continue;
                    int cx = pcx + dx, cz = pcz + dz;
                    if (!cfg.inBounds(cx * CS, cz * CS) || get(cx, cz)) continue;
                    auto c = std::make_unique<Chunk>(cx, cz);
                    generate(*c, cfg);
                    chunks[key(cx, cz)] = std::move(c);
                    genBudget--;
                }
        for (auto& kv : chunks) {
            Chunk& c = *kv.second;
            if (meshBudget > 0 && c.dirty && std::max(std::abs(c.cx - pcx), std::abs(c.cz - pcz)) < view) {
                mesh(c);
                meshBudget--;
            }
        }
    }

    struct Hit { bool ok = false; int x = 0, y = 0, z = 0, px = 0, py = 0, pz = 0; };
    // Пересечение луча с блоками (DDA). (x,y,z) — блок, (px,py,pz) — пустая клетка перед ним.
    Hit raycast(double ox, double oy, double oz, float dx, float dy, float dz, float maxD = 6.f) {
        Hit h;
        const double INF = 1e30;
        int x = int(std::floor(ox)), y = int(std::floor(oy)), z = int(std::floor(oz));
        int px = x, py = y, pz = z;
        int sx = dx > 0 ? 1 : -1, sy = dy > 0 ? 1 : -1, sz = dz > 0 ? 1 : -1;
        double tdx = dx != 0 ? std::fabs(1.0 / dx) : INF, tdy = dy != 0 ? std::fabs(1.0 / dy) : INF, tdz = dz != 0 ? std::fabs(1.0 / dz) : INF;
        double tmx = dx > 0 ? (x + 1 - ox) / dx : (dx < 0 ? (ox - x) / -dx : INF);
        double tmy = dy > 0 ? (y + 1 - oy) / dy : (dy < 0 ? (oy - y) / -dy : INF);
        double tmz = dz > 0 ? (z + 1 - oz) / dz : (dz < 0 ? (oz - z) / -dz : INF);
        double t = 0;
        while (t <= maxD) {
            uint8_t b = blockAt(x, y, z);
            if (b != AIR && b != WATER) { h.ok = true; h.x = x; h.y = y; h.z = z; h.px = px; h.py = py; h.pz = pz; return h; }
            px = x; py = y; pz = z;
            if (tmx < tmy && tmx < tmz) { t = tmx; x += sx; tmx += tdx; }
            else if (tmy < tmz) { t = tmy; y += sy; tmy += tdy; }
            else { t = tmz; z += sz; tmz += tdz; }
        }
        return h;
    }

    void markDirty(int cx, int cz) { if (Chunk* n = get(cx, cz)) n->dirty = true; }

    bool setBlock(int wx, int y, int wz, uint8_t id) {
        if (y < 1 || y >= CH - 1 || !cfg.inBounds(wx, wz)) return false;  // дно (y=0) не ломается
        Chunk* c = get(fdiv(wx, CS), fdiv(wz, CS));
        if (!c) return false;
        int lx = wx - c->cx * CS, lz = wz - c->cz * CS;
        if (c->at(lx, y, lz) == TORCH)
            c->torches.erase(std::remove(c->torches.begin(), c->torches.end(), std::array<int, 3>{wx, y, wz}), c->torches.end());
        c->at(lx, y, lz) = id;
        if (id == TORCH) c->torches.push_back({wx, y, wz});
        mesh(*c);  // сразу, чтобы изменение было видно в этом же кадре
        if (lx == 0) markDirty(c->cx - 1, c->cz);
        if (lx == CS - 1) markDirty(c->cx + 1, c->cz);
        if (lz == 0) markDirty(c->cx, c->cz - 1);
        if (lz == CS - 1) markDirty(c->cx, c->cz + 1);
        return true;
    }

    // Адаптивная дальность: держим ~60 FPS на слабых устройствах.
    void tune(float frameMs) {
        smoothMs = smoothMs * 0.95f + frameMs * 0.05f;
        if (smoothMs > 18.f && view > VMIN) { view--; smoothMs = 16.f; }
        else if (smoothMs < 12.f && view < VMAX) { view++; smoothMs = 16.f; }
    }
};

// ───────────────────────── Шейдеры (встроенные) ─────────────────────────
static const char* VS = R"(#version 300 es
layout(location=0) in vec3 aPos;
layout(location=1) in vec2 aUV;
layout(location=2) in float aShade;
uniform mat4 uVP;
uniform vec3 uOff;      // смещение чанка относительно камеры (камера в нуле → нет дрожания на больших координатах)
out vec2 vUV; out float vShade; out vec3 vRel;
void main(){
  vec3 p = aPos + uOff;
  vRel = p; vUV = aUV; vShade = aShade;
  gl_Position = uVP * vec4(p, 1.0);
})";

static const char* FS = R"(#version 300 es
precision mediump float;
in vec2 vUV; in float vShade; in vec3 vRel;
uniform sampler2D uAtlas;
uniform vec3 uSky;
uniform float uDay;       // 0 ночь .. 1 день
uniform float uFog;       // дальность тумана
uniform vec4 uLights[8];  // xyz — позиция относительно камеры, w — радиус (0 = выкл). [0] — факел в руке
uniform vec3 uTorchCol;
uniform float uTime;
uniform float uEmis;      // свечение (факел в руке)
uniform vec2 uRes;        // размер экрана (для виньетки)
out vec4 o;
void main(){
  vec4 t = texture(uAtlas, vUV);
  if (t.a < 0.5) discard;
  // ламповая палитра: тёплый день и мягкий сине-фиолетовый уютный вечер
  vec3 ambCol = mix(vec3(0.13, 0.14, 0.26), vec3(1.0, 0.95, 0.84), uDay);
  vec3 light = ambCol * mix(0.55, 1.0, uDay) * vShade;
  float flick = 0.92 + 0.08 * sin(uTime * 13.0) + 0.04 * sin(uTime * 31.0);
  for (int i = 0; i < 8; i++) {
    float r = uLights[i].w;
    if (r > 0.0) {
      vec3 d = vRel - uLights[i].xyz;
      float a = clamp(1.0 - dot(d, d) / (r * r), 0.0, 1.0);
      light += uTorchCol * (a * a * 1.5 + a * 0.25) * flick;  // яркое ядро + широкое мягкое свечение
    }
  }
  vec3 c = t.rgb * light + t.rgb * uEmis;
  float f = clamp(length(vRel) / uFog, 0.0, 1.0);
  vec3 fogCol = mix(vec3(0.10, 0.11, 0.20), vec3(1.0, 0.84, 0.64), uDay);  // тёплая дымка
  c = mix(c, fogCol, f * f);
  c = c / (1.0 + c * 0.22);                          // мягкий тонмаппинг
  float l = dot(c, vec3(0.299, 0.587, 0.114));
  c = mix(vec3(l), c, 1.12) * vec3(1.05, 1.0, 0.9);  // чуть насыщеннее и теплее
  vec2 q = gl_FragCoord.xy / uRes - 0.5;
  c *= 1.0 - 0.9 * dot(q, q);                        // виньетка
  o = vec4(c, 1.0);
})";

static GLuint compile(GLenum type, const char* src) {
    GLuint s = glCreateShader(type);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    return s;
}

// Процедурный атлас 8x8 тайлов по 16px — собственные текстуры; можно подменить своим PNG.
static GLuint makeAtlas() {
    static const uint8_t TC[11][3] = {{98,168,72},{121,85,58},{121,85,58},{125,125,130},{219,207,142},
                                      {50,100,200},{170,130,80},{101,76,45},{160,125,75},{255,190,70},{200,230,240}};
    const int W = ATL * 16;
    std::vector<uint8_t> px(W * W * 4, 0);
    for (int t = 0; t < 11; t++)
        for (int y = 0; y < 16; y++)
            for (int x = 0; x < 16; x++) {
                int ox = (t % ATL) * 16 + x, oy = (t / ATL) * 16 + y;
                float n = (hash2(x, y, t + 7) - 0.5f) * 24.f;
                const uint8_t* col = TC[t];
                float r = col[0], g = col[1], b = col[2];
                if (t == 1 && y < 4) { r = 98; g = 168; b = 72; }
                uint8_t a = 255;
                if (t == 10) a = (x == 0 || y == 0 || x == 15 || y == 15) ? 255 : 0;
                uint8_t* p = &px[(oy * W + ox) * 4];
                p[0] = uint8_t(std::clamp(r + n, 0.f, 255.f));
                p[1] = uint8_t(std::clamp(g + n, 0.f, 255.f));
                p[2] = uint8_t(std::clamp(b + n, 0.f, 255.f));
                p[3] = a;
            }
    GLuint tex;
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, W, W, 0, GL_RGBA, GL_UNSIGNED_BYTE, px.data());
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    return tex;
}

// ───────────────────────── Камера / матрицы ─────────────────────────
struct M4 { float m[16]; };
struct Camera { double x, y, z; float yaw, pitch, fov = 1.15f, aspect = 16.f / 9.f; };

static M4 mul(const M4& a, const M4& b) {
    M4 r{};
    for (int c = 0; c < 4; c++)
        for (int rr = 0; rr < 4; rr++)
            for (int k = 0; k < 4; k++) r.m[c * 4 + rr] += a.m[k * 4 + rr] * b.m[c * 4 + k];
    return r;
}
static M4 persp(float fovy, float asp, float n, float f) {
    float t = 1.f / std::tan(fovy * .5f);
    M4 r{};
    r.m[0] = t / asp; r.m[5] = t; r.m[10] = (f + n) / (n - f); r.m[11] = -1; r.m[14] = 2 * f * n / (n - f);
    return r;
}

// ───────────────────────── Игра / рендер ─────────────────────────
struct Game {
    World world;
    GLuint prog = 0, atlas = 0, handVbo = 0;
    int handCount = 0;
    GLint uVP, uOff, uAtlas, uSky, uDay, uFog, uLights, uTorch, uTime, uEmis, uRes;
    float resX = 1280, resY = 720;
    bool torchInHand = true;
    uint8_t selected = PLANKS;

    static void forward(const Camera& cam, float out[3]) {
        float cy = std::cos(cam.yaw), sy = std::sin(cam.yaw), cp = std::cos(cam.pitch), sp = std::sin(cam.pitch);
        out[0] = -sy * cp; out[1] = sp; out[2] = -cy * cp;
    }
    void breakBlock(const Camera& cam) {
        float f[3]; forward(cam, f);
        auto h = world.raycast(cam.x, cam.y, cam.z, f[0], f[1], f[2]);
        if (h.ok) world.setBlock(h.x, h.y, h.z, AIR);
    }
    void placeBlock(const Camera& cam) {
        float f[3]; forward(cam, f);
        auto h = world.raycast(cam.x, cam.y, cam.z, f[0], f[1], f[2]);
        if (!h.ok) return;
        int fx = int(std::floor(cam.x)), fz = int(std::floor(cam.z)), ey = int(std::floor(cam.y));
        if (h.px == fx && h.pz == fz && (h.py == ey || h.py == ey - 1)) return;  // не ставим блок внутрь игрока
        world.setBlock(h.px, h.py, h.pz, selected);
    }
    void nextBlock() {
        static const uint8_t L[] = {PLANKS, STONE, GLASS, TORCH, DIRT, LOG, SAND};
        size_t i = 0;
        while (i < 7 && L[i] != selected) i++;
        selected = L[(i + 1) % 7];
    }

    void init(const WorldConfig& cfg) {
        world.cfg = cfg;
        GLuint vs = compile(GL_VERTEX_SHADER, VS), fs = compile(GL_FRAGMENT_SHADER, FS);
        prog = glCreateProgram();
        glAttachShader(prog, vs); glAttachShader(prog, fs); glLinkProgram(prog);
        auto L = [&](const char* n) { return glGetUniformLocation(prog, n); };
        uVP = L("uVP"); uOff = L("uOff"); uAtlas = L("uAtlas"); uSky = L("uSky"); uDay = L("uDay");
        uFog = L("uFog"); uLights = L("uLights"); uTorch = L("uTorchCol"); uTime = L("uTime"); uEmis = L("uEmis"); uRes = L("uRes");
        atlas = makeAtlas();
        std::vector<float> v;  // модель факела в руке: палка + «пламя»
        emitBox(v, -0.025f, -0.16f, -0.025f, 0.025f, 0.06f, 0.025f, 7);
        emitBox(v, -0.035f, 0.06f, -0.035f, 0.035f, 0.13f, 0.035f, 9);
        handCount = int(v.size() / 6);
        glGenBuffers(1, &handVbo);
        glBindBuffer(GL_ARRAY_BUFFER, handVbo);
        glBufferData(GL_ARRAY_BUFFER, v.size() * sizeof(float), v.data(), GL_STATIC_DRAW);
        glEnable(GL_DEPTH_TEST); glEnable(GL_CULL_FACE);
    }

    static void bindMesh(GLuint vbo) {
        glBindBuffer(GL_ARRAY_BUFFER, vbo);
        glEnableVertexAttribArray(0); glVertexAttribPointer(0, 3, GL_FLOAT, GL_FALSE, 24, (void*)0);
        glEnableVertexAttribArray(1); glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 24, (void*)12);
        glEnableVertexAttribArray(2); glVertexAttribPointer(2, 1, GL_FLOAT, GL_FALSE, 24, (void*)20);
    }

    void frame(float dtSec, float time, float dayLight, const Camera& cam) {
        world.tune(dtSec * 1000.f);
        world.stream(cam.x, cam.z);

        float cy = std::cos(cam.yaw), sy = std::sin(cam.yaw), cp = std::cos(cam.pitch), sp = std::sin(cam.pitch);
        float f[3] = {-sy * cp, sp, -cy * cp}, r[3] = {cy, 0, -sy};
        float u[3] = {r[1]*f[2]-r[2]*f[1], r[2]*f[0]-r[0]*f[2], r[0]*f[1]-r[1]*f[0]};
        M4 view{};
        view.m[0]=r[0]; view.m[4]=r[1]; view.m[8]=r[2];
        view.m[1]=u[0]; view.m[5]=u[1]; view.m[9]=u[2];
        view.m[2]=-f[0]; view.m[6]=-f[1]; view.m[10]=-f[2]; view.m[15]=1;
        M4 vp = mul(persp(cam.fov, cam.aspect, 0.1f, 400.f), view);

        float sky[3] = {1.0f, 0.84f, 0.64f};  // тёплое небо
        glClearColor(0.10f + (sky[0] - 0.10f) * dayLight, 0.11f + (sky[1] - 0.11f) * dayLight, 0.20f + (sky[2] - 0.20f) * dayLight, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glUseProgram(prog);
        glUniformMatrix4fv(uVP, 1, GL_FALSE, vp.m);
        glUniform1i(uAtlas, 0);
        glUniform3f(uSky, sky[0], sky[1], sky[2]);
        glUniform1f(uDay, dayLight);
        glUniform1f(uFog, std::max(24.f, world.view * CS * 0.95f));
        glUniform1f(uTime, time);
        glUniform2f(uRes, resX, resY);
        glUniform3f(uTorch, 1.0f, 0.55f, 0.20f);
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_2D, atlas);

        // Свет: [0] — факел в руке, остальные — ближайшие поставленные факелы
        float lights[8][4] = {};
        float hand[3] = {f[0]*0.55f + r[0]*0.28f - u[0]*0.22f, f[1]*0.55f + r[1]*0.28f - u[1]*0.22f, f[2]*0.55f + r[2]*0.28f - u[2]*0.22f};
        if (torchInHand) { lights[0][0] = hand[0]; lights[0][1] = hand[1]; lights[0][2] = hand[2]; lights[0][3] = 9.f; }
        std::vector<std::array<float, 5>> near;  // x,y,z,r,dist2
        for (auto& kv : world.chunks)
            for (auto& t : kv.second->torches) {
                float rx = float(t[0] + .5 - cam.x), ry = float(t[1] + .5 - cam.y), rz = float(t[2] + .5 - cam.z);
                float d2 = rx*rx + ry*ry + rz*rz;
                if (d2 < 30 * 30) near.push_back({rx, ry, rz, 8.f, d2});
            }
        std::sort(near.begin(), near.end(), [](auto& a, auto& b) { return a[4] < b[4]; });
        for (size_t i = 0; i < near.size() && i < 7; i++)
            for (int q = 0; q < 4; q++) lights[i + 1][q] = near[i][q];
        glUniform4fv(uLights, 8, &lights[0][0]);

        // Мир
        glUniform1f(uEmis, 0.f);
        for (auto& kv : world.chunks) {
            Chunk& c = *kv.second;
            if (!c.vbo || !c.vcount) continue;
            float rx = float(c.cx * CS + 8 - cam.x), rz = float(c.cz * CS + 8 - cam.z);
            if (rx * f[0] + rz * f[2] < -CS * 1.5f && (rx*rx + rz*rz) > 40 * 40) continue;  // грубое отсечение «за спиной»
            glUniform3f(uOff, float(c.cx * CS - cam.x), float(-cam.y), float(c.cz * CS - cam.z));
            bindMesh(c.vbo);
            glDrawArrays(GL_TRIANGLES, 0, c.vcount);
        }

        // Факел в руке: рисуем поверх мира, светится сам (uEmis) и освещает руку/стены
        if (torchInHand) {
            glClear(GL_DEPTH_BUFFER_BIT);
            glUniform1f(uEmis, 0.9f + 0.1f * std::sin(time * 13.f));
            glUniform3f(uOff, hand[0], hand[1], hand[2]);
            bindMesh(handVbo);
            glDrawArrays(GL_TRIANGLES, 0, handCount);
        }
    }
};

}  // namespace lumen
