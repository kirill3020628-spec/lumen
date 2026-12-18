// Lumen Blocks — Android-слой (NativeActivity + EGL + тач-управление)
#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <android/input.h>
#include <android/log.h>
#include <android_native_app_glue.h>

#include <chrono>

#include "engine.cpp"

using namespace lumen;

// ── Размер мира: S864 / S1024 / S2048 / S5096 / Infinite ──
static const WorldSize WORLD_SIZE = WorldSize::S1024;

struct App {
    android_app* app = nullptr;
    EGLDisplay dpy = EGL_NO_DISPLAY;
    EGLSurface surf = EGL_NO_SURFACE;
    EGLContext ctx = EGL_NO_CONTEXT;
    int w = 0, h = 0;
    bool ready = false, spawned = false;

    Game game;
    Camera cam{0, 80, 0, 0.f, 0.f};
    double px = 0, py = 80, pz = 0;  // ноги игрока
    float vy = 0;
    bool onGround = false;
    float time = 0;

    // тач
    int movePtr = -1, lookPtr = -1;
    float mox = 0, moy = 0, moveX = 0, moveY = 0, llx = 0, lly = 0, travel = 0;
    std::chrono::steady_clock::time_point lookDown;
    bool wantJump = false;
};

static bool solid(Game& g, int x, int y, int z) {
    uint8_t b = g.world.blockAt(x, y, z);
    return b != AIR && b != WATER && b != TORCH;
}
// Игрок: 0.6 x 1.8 блока
static bool blocked(Game& g, double x, double y, double z) {
    for (int dx = 0; dx < 2; dx++)
        for (int dz = 0; dz < 2; dz++)
            for (int k = 0; k < 3; k++) {
                int bx = int(std::floor(x + (dx ? 0.3 : -0.3)));
                int bz = int(std::floor(z + (dz ? 0.3 : -0.3)));
                int by = int(std::floor(y + 0.05 + k * 0.85));
                if (solid(g, bx, by, bz)) return true;
            }
    return false;
}

static void spawn(App& s) {
    int h = terrainHeight(0, 0, s.game.world.cfg.seed);
    s.px = 0.5; s.pz = 0.5; s.py = std::max(h, SEA + 1) + 2;
    s.spawned = true;
}

static void step(App& s, float dt) {
    Game& g = s.game;
    int cx = fdiv(int(std::floor(s.px)), CS), cz = fdiv(int(std::floor(s.pz)), CS);
    if (g.world.get(cx, cz)) {  // пока чанк под ногами не загружен — не падаем
        float yaw = s.cam.yaw;
        float fx = -std::sin(yaw), fz = -std::cos(yaw), rx = std::cos(yaw), rz = -std::sin(yaw);
        float speed = 4.3f;
        double dx = (fx * -s.moveY + rx * s.moveX) * speed * dt;
        double dz = (fz * -s.moveY + rz * s.moveX) * speed * dt;
        bool hitWall = false;
        if (!blocked(g, s.px + dx, s.py, s.pz)) s.px += dx; else if (dx != 0) hitWall = true;
        if (!blocked(g, s.px, s.py, s.pz + dz)) s.pz += dz; else if (dz != 0) hitWall = true;

        if (s.onGround && (s.wantJump || (hitWall && !blocked(g, s.px + dx * 3, s.py + 1.0, s.pz + dz * 3)))) {
            s.vy = 7.5f; s.onGround = false;  // прыжок / авто-прыжок на ступеньку
        }
        s.wantJump = false;
        s.vy -= 22.f * dt;
        double ny = s.py + s.vy * dt;
        if (blocked(g, s.px, ny, s.pz)) {
            if (s.vy < 0) s.onGround = true;
            s.vy = 0;
        } else {
            s.py = ny;
            s.onGround = false;
        }
        if (s.py < -20) spawn(s);
    }
    s.cam.x = s.px; s.cam.y = s.py + 1.6; s.cam.z = s.pz;
}

// ── EGL ──
static bool initEGL(App& s) {
    s.dpy = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    eglInitialize(s.dpy, nullptr, nullptr);
    const EGLint attr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES3_BIT, EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                           EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_DEPTH_SIZE, 16, EGL_NONE};
    EGLConfig cfg; EGLint n = 0;
    eglChooseConfig(s.dpy, attr, &cfg, 1, &n);
    if (!n) return false;
    s.surf = eglCreateWindowSurface(s.dpy, cfg, s.app->window, nullptr);
    const EGLint ctxAttr[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
    s.ctx = eglCreateContext(s.dpy, cfg, EGL_NO_CONTEXT, ctxAttr);
    if (!eglMakeCurrent(s.dpy, s.surf, s.surf, s.ctx)) return false;
    eglQuerySurface(s.dpy, s.surf, EGL_WIDTH, &s.w);
    eglQuerySurface(s.dpy, s.surf, EGL_HEIGHT, &s.h);
    eglSwapInterval(s.dpy, 1);
    glViewport(0, 0, s.w, s.h);
    return true;
}
static void termEGL(App& s) {
    // GL-объекты умрут вместе с контекстом: сбрасываем, чанки перестроятся при возврате
    for (auto& kv : s.game.world.chunks) { kv.second->vbo = 0; kv.second->dirty = true; }
    if (s.dpy != EGL_NO_DISPLAY) {
        eglMakeCurrent(s.dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
        if (s.ctx != EGL_NO_CONTEXT) eglDestroyContext(s.dpy, s.ctx);
        if (s.surf != EGL_NO_SURFACE) eglDestroySurface(s.dpy, s.surf);
        eglTerminate(s.dpy);
    }
    s.dpy = EGL_NO_DISPLAY; s.ctx = EGL_NO_CONTEXT; s.surf = EGL_NO_SURFACE;
    s.ready = false;
}

static void onCmd(android_app* a, int32_t cmd) {
    App* s = static_cast<App*>(a->userData);
    if (cmd == APP_CMD_INIT_WINDOW && a->window) {
        if (initEGL(*s)) {
            WorldConfig cfg; cfg.size = WORLD_SIZE; cfg.seed = 12345;
            s->game.init(cfg);
            s->game.resX = float(s->w); s->game.resY = float(s->h);
            s->cam.aspect = float(s->w) / float(s->h);
            if (!s->spawned) spawn(*s);
            s->ready = true;
        }
    } else if (cmd == APP_CMD_TERM_WINDOW) {
        termEGL(*s);
    }
}

// ── Тач ──
// Левая половина экрана — джойстик. Правая — обзор: короткий тап ломает, долгий ставит блок.
// Углы: верх-право — смена блока, низ-право — прыжок, верх-лево — факел в руке вкл/выкл.
static int32_t onInput(android_app* a, AInputEvent* e) {
    App* s = static_cast<App*>(a->userData);
    if (AInputEvent_getType(e) != AINPUT_EVENT_TYPE_MOTION) return 0;
    int32_t act = AMotionEvent_getAction(e);
    int flags = act & AMOTION_EVENT_ACTION_MASK;
    int idx = (act & AMOTION_EVENT_ACTION_POINTER_INDEX_MASK) >> AMOTION_EVENT_ACTION_POINTER_INDEX_SHIFT;
    float W = float(s->w), H = float(s->h);
    float unit = W * 0.12f;

    if (flags == AMOTION_EVENT_ACTION_DOWN || flags == AMOTION_EVENT_ACTION_POINTER_DOWN) {
        int id = AMotionEvent_getPointerId(e, idx);
        float x = AMotionEvent_getX(e, idx), y = AMotionEvent_getY(e, idx);
        if (x > W * 0.85f && y < H * 0.15f) { s->game.nextBlock(); return 1; }
        if (x < W * 0.15f && y < H * 0.15f) { s->game.torchInHand = !s->game.torchInHand; return 1; }
        if (x > W * 0.8f && y > H * 0.7f) { s->wantJump = true; return 1; }
        if (x < W * 0.5f && s->movePtr < 0) { s->movePtr = id; s->mox = x; s->moy = y; }
        else if (s->lookPtr < 0) {
            s->lookPtr = id; s->llx = x; s->lly = y; s->travel = 0;
            s->lookDown = std::chrono::steady_clock::now();
        }
        return 1;
    }
    if (flags == AMOTION_EVENT_ACTION_MOVE) {
        int n = int(AMotionEvent_getPointerCount(e));
        for (int i = 0; i < n; i++) {
            int id = AMotionEvent_getPointerId(e, i);
            float x = AMotionEvent_getX(e, i), y = AMotionEvent_getY(e, i);
            if (id == s->movePtr) {
                s->moveX = std::clamp((x - s->mox) / unit, -1.f, 1.f);
                s->moveY = std::clamp((y - s->moy) / unit, -1.f, 1.f);
            } else if (id == s->lookPtr) {
                float dx = x - s->llx, dy = y - s->lly;
                s->cam.yaw -= dx * 0.004f;
                s->cam.pitch = std::clamp(s->cam.pitch - dy * 0.004f, -1.5f, 1.5f);
                s->travel += std::fabs(dx) + std::fabs(dy);
                s->llx = x; s->lly = y;
            }
        }
        return 1;
    }
    if (flags == AMOTION_EVENT_ACTION_UP || flags == AMOTION_EVENT_ACTION_POINTER_UP || flags == AMOTION_EVENT_ACTION_CANCEL) {
        int id = AMotionEvent_getPointerId(e, idx);
        if (id == s->movePtr) { s->movePtr = -1; s->moveX = s->moveY = 0; }
        if (id == s->lookPtr) {
            s->lookPtr = -1;
            float held = std::chrono::duration<float>(std::chrono::steady_clock::now() - s->lookDown).count();
            if (flags != AMOTION_EVENT_ACTION_CANCEL && s->travel < 20.f) {
                if (held < 0.35f) s->game.breakBlock(s->cam);
                else s->game.placeBlock(s->cam);
            }
        }
        return 1;
    }
    return 0;
}

void android_main(android_app* app) {
    App s;
    s.app = app;
    app->userData = &s;
    app->onAppCmd = onCmd;
    app->onInputEvent = onInput;

    auto last = std::chrono::steady_clock::now();
    while (true) {
        int events;
        android_poll_source* src;
        while (ALooper_pollOnce(s.ready ? 0 : -1, nullptr, &events, reinterpret_cast<void**>(&src)) >= 0) {
            if (src) src->process(app, src);
            if (app->destroyRequested) { termEGL(s); return; }
        }
        if (!s.ready) continue;

        auto now = std::chrono::steady_clock::now();
        float dt = std::min(std::chrono::duration<float>(now - last).count(), 0.1f);
        last = now;
        s.time += dt;

        step(s, dt);
        float day = std::clamp(0.5f + 0.6f * std::sin(s.time * 0.03f), 0.f, 1.f);  // медленная смена дня и вечера
        s.game.frame(dt, s.time, day, s.cam);
        eglSwapBuffers(s.dpy, s.surf);
    }
}
